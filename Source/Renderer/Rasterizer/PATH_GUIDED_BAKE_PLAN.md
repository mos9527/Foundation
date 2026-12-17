# Path guiding for baked lighting

The [lightmap guide](../Shaders/ILightmapGuide.h) in [the LM baker](LIGHTMAP_PLAN.md#diffuse-transport-and-sampling) is the starting point. The next question is how to sample [APV](APV_PLAN.md) transfer once for many future skies, sun positions and receivers. Keep the diffuse surface cache (DSC) frozen throughout final gather. All guide data lives in bake scratch memory. No asset format or runtime changes are needed.

## A. Iterative lightmap guiding

The LM baker enables **Guided gather** and **Guide feedback** by default. Use `--no-guide-feedback` for the frozen control or `--no-guided-gather` for uniform sampling. The [sampling notes](LIGHTMAP_PLAN.md#diffuse-transport-and-sampling) describe snapshot lifetime and path weights.

Compare the current frozen guide against feedback from subsequent final gather paths. Keep the same 8 × 8 equal-solid-angle bins, nearby receiver selection, smoothed RGB second moment, 25% uniform mixture and arithmetic mean of path estimates. The explicit light sample at the receiver stays outside the guide. Keep both sides of emissive MIS consistent with the PDF in effect when each path was drawn.

- Start with 64 uniform paths per texel. Try rebuilding the CDF at 256, 1024 and 4096 cumulative paths when another block remains. These are experiment settings, not a published schedule.
- Collect squared incoming RGB length divided by the **sampling density** for that direction. Using the squared importance-weighted estimate would apply the inverse density twice. Preserve the original PDF for each contribution to L0, L1 and the cosine reference.
- Read one immutable distribution per round. Collect feedback independently of those reads, use stable task indices across compaction and avoid reading partially updated neighbors. The pilot and all subsequent samples count toward the final result.
- Compare uniform, frozen and iterative sampling on an analytic indirect reflector, a directly visible emitter and Lightwell. Hold budgets and sampling sequences fixed before testing adaptive stopping. Record Eref and signed L1 error, energy bias, dark and bright regions, actual paths, convergence, gather time, total bake time and additional scratch memory. Compare similar wall times as well as equal path counts.

### Initial measurements

The frozen control uses the 64-path pilot only. Both guided modes include their pilot in the final estimate. The [analytic reflector and emitter tests](../../../Examples/Renderer/TestLightmap.py) use 124 × 124 receiver texels, no DSC and the same stratified 64-ray blocks. In the small reflector test at 4096 spp, Eref RMSE dropped from 0.000414 to 0.000300 with feedback. Feedback at 2560 spp gave approximately the frozen 4096 spp error. In the larger emitter test at 4096 spp, the reduction was 4.7%.

Lightwell results below are medians of three runs in rotating order on an RTX 5060, with a 1024² atlas, 386392 covered texels, three bounces, DSC with 64 training paths and a 5% cache target. Adaptive gather targets 1% RSE. The fixed budgets set the minimum equal to the maximum. Compare linear Eref and signed L1 against separate noisy 16384 spp uncached references for full and indirect-only lighting.

| Lighting | Frozen → feedback Eref RMSE | Frozen → feedback L1 RMSE | Frozen → feedback gather time |
|---|---|---|---|
| Full, 4096 spp | 0.005741 → 0.005721 | 0.006724 → 0.006678 | 5.555 → 5.678 s |
| Full, 4096–8192 spp | 0.005518 → 0.005505 | 0.006458 → 0.006439 | 8.892 → 8.895 s |
| Indirect only, 4096 spp | 0.003475 → 0.003429 | 0.003812 → 0.003746 | 4.691 → 4.737 s |

The adaptive run retired 3605 additional texels at the target. Overall time stayed within run-to-run variation. The frozen and uniform modes remain available for comparisons. The biggest benefit appeared where a small part of the hemisphere provided most of the indirect energy.

## B. Path guiding for relightable probes

B0, B1 and B2 are available under **Next bake → Gather guide** in the Editor and via `--guide=uniform|transport|relit` in ExampleRenderer_Probes. Uniform remains the default. B3, B4 and E are research proposals. The guide applies only to PRT final gather. Placement, probe-to-cache mapping, DSC refinement and cell visibility keep their original sampling sequences.

### What should the guide learn?

Let T be one sample of the transfer operator given first direction w and subsequent random choices. Include the SH projection and subsequent path weights in T. Leave out the first-direction reciprocal PDF. Let L encode a lighting state, including a constant for fixed emitters. For a linear receiver response R, use the conditional RMS of the relit sample as the proposal target.

    q(w) ∝ sqrt(E[ ||R T(w) L||² | w ])

This minimizes the direction-dependent second moment in an equal-cost, independent-sample model with a fixed cache. For an independent lighting prior, M = E[LLᵀ] gives the same squared target as E[tr(Tᵀ Rᵀ R T M) | w]. Keep the uncentered second moment, including correlations. A small ensemble of lighting states can evaluate this expression without storing a matrix per bin.

| Experiment | Proposal target |
|---|---|
| B0 | Existing randomized, stratified uniform sphere |
| B1 | RMS over fixed RGB, four sky bounce columns, optional five sun columns and scalar sky visibility |
| B2 | RMS after relighting each path under several skies and sun positions |
| B3 | Include actual receiver normals, probe interpolation and cell visibility in R |
| B4 | Protect rare lighting states by constraining worst-case error alongside average error |

For an orthonormal SH band, the sum of squared basis functions is constant over the sphere. Even with per-band cosine convolution, an equal-weight coefficient norm cannot see which normals use a probe. The four sky bounce basis values also have constant squared norm for an uncached sky escape. B1 can still learn throughput, occlusion and emission. B2 should distinguish paths with similar throughput that respond differently to the lighting ensemble.

The tracer samples one of five sun slots and multiplies its contribution by five. A cache hit can also supply all five columns. Learn from the actual noisy estimator. Squaring a single sampled slot cannot recover correlations between mutually exclusive direct sun samples. Compare paired or joint direction and sun sampling separately. Keep the direction PDF independent of the sampled slot in the first experiment.

### First implementation

The [probe guide](../Shaders/IProbeGuide.h) uses the [same CDF and smoothing kernel](../Shaders/IBakeGuide.h) as LM. The first 64 stratified rays cover an 8 × 8 equal-area sphere grid in a random frame fixed per probe. Subsequent blocks change the azimuth scramble and sun-slot shift. Warp both stratified coordinates through the CDF and mix 25% uniform mass for full support. For density d relative to uniform, accumulate the squared target divided by d for feedback and multiply the SH projection by 1/d for every column including visibility. Keep every estimate with its original sampling weight. Rebuild after 64, 256, 1024 and 4096 paths if another block remains.

The [trace shader](../Shaders/ECSProbeTrace.slang) indexes moments and CDFs by the original task through queue compaction. Each probe adds 544 bytes of temporary storage, at most 1.0625 MiB per 2048-probe chunk. No guide survives the bake. The guide kernels currently run in a variant of the full trace shader, so measure training as well as gathering.

B2 tests two skies proportional to `1 + 0.6 y ± 0.6 x`, crossed with the available sun slots. Use the authored sky and sun RGB scales, with unit white for a disabled light. This is a small prior, independent of any HDRI detail. Evaluate the direct sky along the sampled direction and the bounce response through the four sky columns. The direct term approximates the effect of runtime SH truncation. These choices affect sample allocation only. All lighting states can still be resolved from the same FAPV.

### Evaluation

- Compare B0, B1 and B2 at equal path counts and similar total time. Rotate run order, use independent reference seeds, and separate uncached runs from runs with identical DSC training settings. Record guide memory, path count and signed energy drift.
- Measure linear RGB after [relighting](../GPUScene/Probes.cpp) and [surface reconstruction](../Shaders/ProbeLighting.h). Include held-out sky gradients, interpolated low sun, fixed-only light, small windows and occlusion boundaries. Report RMSE, P95 and the worst lighting state. Track L0, L1, L2 and sky visibility separately. The current DC-based gather RSE cannot establish directional accuracy.
- Verify support, pilot accounting, short final blocks, queue compaction, async submissions and chunk reuse before enabling adaptive stopping in comparisons. Keep uniform as the default while evaluating regressions.

### First results on RTX 5060

Fixed 4096 paths per valid probe, four bounces, a 60° half arc and fixed DSC training at 2048 paths. Compare against the average of two uncached 131072-path uniform bakes (seeds 81 and 82). Entries are medians over seeds 3, 7 and 11 with rotated guide order. Rooms uses the example with `--visibility-only --sun=0` (1108 valid probes). Lightwell uses a 21 × 5 × 20 classified grid from (-13.8, 0.25, -13.8) to (13.8, 4.2, 11.8), with 2091 valid probes. Both use fixed layouts without adaptive subdivision.

Resolve decoded transfer in linear RGB for the six axis normals at each valid probe, before clamping and spatial interpolation. Test fixed lighting alone, the scene sky with the sun at 0° and ±45°, and two sunless skies with gradients `1 + 0.45 y - 0.55 z` and `2 (1 + 0.3 x + 0.1 y + 0.65 z)` times the scene sky tint. **All** pools the six states. **Relighting only** subtracts the fixed response and pools the other five. **P95** is the 95th percentile of per-probe all-state RMSE. The reference still has sampling and FP16 error. These measurements do not test surface interpolation.

| Scene | Guide | Paths | All RMSE | Relighting only RMSE | P95 | Bake ms |
|---|---|---:|---:|---:|---:|---:|
| Rooms | Uniform | 4096 | 0.01234 | 0.00229 | 0.02451 | 101 |
| Rooms | Transport | 4096 | 0.00944 | 0.00248 | 0.01863 | 113 |
| Rooms | Relit | 4096 | 0.00940 | 0.00250 | 0.01833 | 113 |
| Rooms | Uniform | 8192 | 0.00917 | 0.00182 | 0.01795 | 108 |
| Lightwell | Uniform | 4096 | 0.00832 | 0.00911 | 0.01445 | 79 |
| Lightwell | Transport | 4096 | 0.00826 | 0.00904 | 0.01472 | 105 |
| Lightwell | Relit | 4096 | 0.00776 | 0.00850 | 0.01348 | 104 |
| Lightwell | Uniform | 6656 | 0.00670 | 0.00733 | 0.01152 | 103 |

Timings are warm wall times within each scene. Rooms includes the example's scene commit and pipeline setup. Lightwell times the blocking bake on the prepared scene. The extra uniform budgets are approximate time controls. Without DSC, all-state RMSE for Uniform / Transport / Relit at 4096 paths was 0.01532 / 0.01324 / 0.01315 in Rooms and 0.00949 / 0.00955 / 0.00927 in Lightwell.

- Rooms benefits mostly from guiding toward fixed emission. Error in the changing component alone increases. Lightwell has no fixed contribution. An initial unit-white prior gave 0.00939 all-state RMSE there with DSC. Matching the authored light scales reduced it to 0.00776.
- In Lightwell with DSC, Relit reduced noon RMSE from 0.01475 to 0.01340 but increased the two sunless errors from 0.00269 and 0.00442 to 0.00311 and 0.00503. Both scenes still favor uniform at similar bake times.
- Next, isolate guide overhead from frame stratification with a fixed-frame uniform control. Profile training and gathering separately. Test a sky-only component in the prior and protect held-out states before adding spatial sharing. Gate any default change on equal-time receiver error and the worst lighting state.

### B3. Receiver-weighted guiding

Start with diffuse GI at a fixed probe layout and DSC. Place area-weighted test points on the static receiving surfaces, with a separate set for evaluation. For moving objects, include a small uniform distribution of positions and normals in occupied space. A camera view alone would leave much of a reusable field unrepresented.

1. At each receiver r, reuse the [runtime lookup](../Shaders/ProbeLighting.h) to emit the final normalized weights a[r,p] for unique probes. Match normal bias, cell visibility, parent blending and shared brick indices. Merge repeated occurrences of a probe before squaring. Start with one volume. Keep reflection normalization and specular visibility as separate validation metrics.
2. Let y[r] contain the nine basis values at the receiver normal. Accumulate a symmetric 9 × 9 matrix per probe, G[p] = Σr area[r] a[r,p]² y[r] y[r]ᵀ. The square follows from independent gather errors conditioned on a frozen cache. Correlated training error needs E. A probe above a floor should favor directions seen from an upward-facing surface.
3. For one direction and lighting state, let h be the nine RGB coefficients after [relighting](../GPUScene/Probes.cpp), including convolution exactly once. The target power is Σrgb hᵀ G[p] h. For paths with separable directional projection h = b(w) L, precompute bᵀ G[p] b at each guide bin using that probe's frame. Direct sky uses the visibility product matrix and needs its own projected response. Compare the bin approximation with a reference that evaluates G per sample. Use B2 when receiver support is missing.
4. Normalize within each probe for directional guiding. Preserve the total influence separately for later allocation across probes. A scalar importance attached to a probe alone cancels during PDF normalization. Retain the uniform component for unseen directions.

Measure decoded surface error against the same layout baked at high spp before comparing to a path-traced scene. This separates integration variance from SH truncation, interpolation and leakage. Test floors, walls, thin partitions and held-out moving receivers. Compare the pilot and matrix cost against the time saved in the gather.

### B4. Protecting difficult lighting states

First test B4 on B2 independently of B3. In Lightwell the scene-scaled prior improved noon but lost accuracy when the sun was off. Begin with three groups of states (sky only, high sun, low sun). Classify the five sun positions by actual elevation along the bake arc. Reserve distinct skies and intermediate sun angles for evaluation.

The cheapest control changes only [ProbeGuidePower](../Shaders/IProbeGuide.h). The two sky gradients already give sky-only power as dot(mean, mean) + dot(delta, delta) before adding the sun. Mix that with B2 using fixed energy scales from a pilot. Sweep sky-only weight over 0, 0.25 and 0.5 with the existing single table. This tests whether the missing sky-only case explains the regression. For dynamic weighting, three 64-bin float tables add 512 bytes per active probe over B2, or 1 MiB per 2048-probe chunk, plus any per-state summary statistics.

1. Track per-state squared contribution in each of the 64 bins. For a sampled state response X and density d relative to uniform, accumulate ||X||²/d into its bin. Use B3's quadratic form if available. Estimate the reference energy e[s] in a pilot, with an absolute floor for near-black states.
2. For each candidate density, predict the variance of the mean per state from the second-moment sum divided by candidate density, minus squared mean, divided by path count. Divide by e[s] for relative squared error. Use an independent validation set to check the ranking. Stratification and guide updates make this a proxy.
3. Start with a fixed mixture of prior and equal state weights. Then try a bounded update toward the highest predicted relative errors at each feedback checkpoint. Rebuild a **single** PDF proportional to sqrt(Σs alpha[s] moment[s,bin] / e[s]), with a floor on state weights and the usual uniform mixture. Always use the actual draw PDF for all transfer columns. Keep the five-way sun draw independent.
4. Sweep the protection strength. Report mean error, worst state, worst decile and per-state spatial P95 at equal wall time. Reject improvements that simply move the error to another held-out sky or reduce precision on fixed emission. Compare with uniform, B2, B3 and B3+B4.

## C. Sharing across probes

Compare B with guides pooled within a brick or cell. Use spatial proximity and visibility to reject neighbors across walls. Test doors, thin surfaces, coarse-to-fine transitions and small sky openings. Measure the effect on early learning and the worst local errors as well as average error. Share directional statistics only.

## D. Minibatch Monte Carlo

**Retired LM experiment.** Both LM and APV retain equal weights per path after PDF and MIS correction. Guide feedback still adapts the sampling distribution. The experimental weighting modes, their shader variant and CLI options were removed after the measurements below.

We held DSC training seeds fixed and varied gather seeds. Rounds began at 0, 64, 256, 1024 and 4096 cumulative paths when budget remained. All variants used the same guide algorithm and emitter MIS.

- Equal weighted each round mean by its path count n.
- Variance used the same paths to estimate each round's mean and the trace of sample covariance across signed SH and Eref. We pooled within-round variances by degrees of freedom, shrank each variance toward the pool with 64 pseudo-samples and weighted by n / max(shrunk variance, pooled variance / 16). Zero pooled variance used path counts. This proxy ignored correlations within a stratified 64-ray block.
- Corrected additionally scaled every plane by the ratio of equal to weighted total Eref luminance over covered texels before packing and padding.
- Independent estimated weights in a separate full gather with a different seed and its own guide on the same frozen DSC. This doubled the gather paths.

### Fixed-budget results on RTX 5060

Linear Eref RMSE for the analytic panels from A without DSC, medians over seeds 0, 3 and 7. The last column uses the same total number of paths as independent weighting.

| Scene | spp | Equal | Variance | Corrected | Independent | Equal at 2× spp |
|---|---:|---:|---:|---:|---:|---:|
| Small reflector | 1024 | 0.000840 | 0.001057 | 0.001078 | 0.000975 | 0.000490 |
| Small reflector | 4096 | 0.000300 | 0.000359 | 0.000359 | 0.000331 | 0.000194 |
| Large emitter | 1024 | 0.005085 | 0.004802 | 0.004805 | 0.004795 | 0.003371 |
| Large emitter | 4096 | 0.002316 | 0.002278 | 0.002278 | 0.002276 | 0.001601 |

On the small reflector, rounds missing rare bright paths can appear precise and gain weight. At 1024 spp the signed mean error was +0.038% for equal, −5.42% for variance, −0.039% for corrected and +0.003% for independent. The 99th percentile absolute errors were 0.00258, 0.00363, 0.00330 and 0.00302. At 4096 spp the same-sample mean error was still −1.56%.

Lightwell, full lighting with the layout and DSC settings from A. The reference averages two new uncached uniform 16384 spp bakes, seeds 121 and 129, with matching source fingerprints and chart masks. It still contains sampling and packing error. Use medians over seeds 0, 1 and 2 at 1024 spp and one run at seed 0 for 4096 spp. Gather times include readback and combining, excluding pipeline setup.

| Mode | 1024 Eref RMSE | 1024 L1 RMSE | Gather s | 4096 Eref RMSE | 4096 L1 RMSE | Gather s |
|---|---:|---:|---:|---:|---:|---:|
| Equal | 0.005411 | 0.005973 | 0.873 | 0.003076 | 0.003759 | 3.377 |
| Variance | 0.005406 | 0.005961 | 0.895 | 0.003079 | 0.003759 | 3.418 |
| Corrected | 0.005426 | 0.005971 | 0.894 | 0.003082 | 0.003758 | 3.434 |
| Independent | 0.005415 | 0.005979 | 1.746 | 0.003074 | 0.003758 | 6.772 |

Keep equal path weights. The large emitter benefited, but Lightwell showed little change and all three variants raised local error on the small reflector. Before trying weighting on relightable probes, test a variance estimate based on independent block means and validate it across held-out lighting states. A single atlas brightness correction has no obvious counterpart for signed transfer under many lights.

## E. Joint allocation of training and gathering

Extend [MapProbes and MeasureProbes](ProbeBake.cpp) beyond DC per probe. For a scalar cache error shared by probes p with first-hit weights h[p,c] and receiver weights w[p], its variance contribution is (Σp w[p] h[p,c])² Var[cell c]. Combine weights before squaring. Treating each lookup as independent can underestimate the error. Generalize to signed SH and relighting before using this approximation to allocate work.

Estimate the reduction in final receiver error per millisecond from another block of cell training or probe gathering. Use an independent pilot to allocate training, freeze the cache, then gather. Repeated gathers with fixed and independently retrained caches should separate sampling noise from shared training error. Compare to an uncached reference to expose spatial bias that more samples cannot fix.

## Background

[Silvennoinen and Sloan, 2019, §§2.2–2.5](https://arisilvennoinen.github.io/Publications/ray_guiding_For_production_lightmap_baking_author_version.pdf) describe iterating the final gather guide and combining estimates. Their clustered directional quadtree differs from the fixed grid used here. [UberBake, §4.2](https://cs.dartmouth.edu/~wjarosz/publications/seyb20uberbake.pdf) uses that technique for the base bake and separate guides for doors.

[Neighborhood transfer](https://cseweb.ucsd.edu/~ravir/6998/papers/p527-sloan.pdf) and [Quantum Break](https://advances.realtimerendering.com/s2015/SIGGRAPH_2015_Remedy_Notes.pdf) establish volumetric relighting precedents. [Variance-aware path guiding](https://doi.org/10.1145/3386569.3392441) motivates the RMS target. [Adaptive Dynamic GI](https://sayan1an.github.io/pdfs/adgi.pdf) allocates probe updates over space and direction. [Spatial MIS for real-time irradiance probes](https://doi.org/10.1109/TVCG.2026.3669877) shares intersections. The research question here is whether a lighting ensemble and downstream receiver error can guide the bake of reusable transfer more efficiently.
