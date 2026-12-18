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

B0 through B3 are available under **Next bake → Gather guide** in the Editor and via `--guide=uniform|transport|relit|receiver` in ExampleRenderer_Probes. Receiver is the default for PRT. B4 is retired, C is a research proposal and E is deferred. The guide applies only to PRT final gather. Placement, probe-to-cache mapping, DSC refinement and cell visibility keep their original sampling sequences.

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
| B4 (retired) | Reweight lighting states to limit regressions relative to Uniform |

For an orthonormal SH band, the sum of squared basis functions is constant over the sphere. Even with per-band cosine convolution, an equal-weight coefficient norm cannot see which normals use a probe. The four sky bounce basis values also have constant squared norm for an uncached sky escape. B1 can still learn throughput, occlusion and emission. B2 should distinguish paths with similar throughput that respond differently to the lighting ensemble.

The tracer samples one of five sun slots and multiplies its contribution by five. A cache hit can also supply all five columns. Learn from the actual noisy estimator. Squaring a single sampled slot cannot recover correlations between mutually exclusive direct sun samples. The direction PDF remains independent of the sampled slot. Joint sampling is deferred.

### First implementation

The [probe guide](../Shaders/IProbeGuide.h) uses the [same CDF and smoothing kernel](../Shaders/IBakeGuide.h) as LM. The first 64 stratified rays cover an 8 × 8 equal-area sphere grid in a random frame fixed per probe. Subsequent blocks change the azimuth scramble and sun-slot shift. Warp both stratified coordinates through the CDF and mix 25% uniform mass for full support. For density d relative to uniform, accumulate the squared target divided by d for feedback and multiply the SH projection by 1/d for every column including visibility. Keep every estimate with its original sampling weight. Rebuild after 64, 256, 1024 and 4096 paths if another block remains.

The [trace shader](../Shaders/ECSProbeTrace.slang) indexes moments and CDFs by the original task through queue compaction. Each probe adds 544 bytes of temporary storage, at most 1.0625 MiB per 2048-probe chunk. No guide survives the bake. Placement, surface-cache training, the receiver survey, active guide training and frozen-guide gathering compile as separate stage shaders so pre-gather and post-checkpoint dispatches do not pay guide occupancy or register overhead.

B2 tests two skies proportional to `1 + 0.6 y ± 0.6 x`, crossed with the available sun slots. Use the authored sky and sun RGB scales, with unit white for a disabled light. This is a small prior, independent of any HDRI detail. Evaluate the direct sky along the sampled direction and the bounce response through the four sky columns. The direct term approximates the effect of runtime SH truncation. These choices affect sample allocation only. All lighting states can still be resolved from the same FAPV.

### Evaluation

- Compare B0, B1 and B2 at equal path counts and similar total time. Rotate run order, use independent reference seeds, and separate uncached runs from runs with identical DSC training settings. Record guide memory, path count and signed energy drift.
- Measure linear RGB after [relighting](../GPUScene/Probes.cpp) and [surface reconstruction](../Shaders/ProbeLighting.h). Include held-out sky gradients, interpolated low sun, fixed-only light, small windows and occlusion boundaries. Report RMSE, P95 and the worst lighting state. Track L0, L1, L2 and sky visibility separately. The current DC-based gather RSE cannot establish directional accuracy.
- Verify support, pilot accounting, short final blocks, queue compaction, async submissions and chunk reuse before enabling adaptive stopping in comparisons. Use `--guide=uniform` as the baseline when evaluating regressions.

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
- B4 tested a sky-only component and protection against regressions. Keep equal-time receiver error and the worst lighting state as criteria for any default change.

### B3. Receiver-weighted guiding

The target is diffuse GI on a set of receiving surfaces at a fixed probe layout and DSC. Reserve independent receiver samples for evaluation. Moving objects may have a different distribution of positions and normals than the static geometry.

1. At each receiver r, reuse the [runtime lookup](../Shaders/ProbeLighting.h) to emit the final normalized weights a[r,p] for unique probes. Match normal bias, cell visibility, parent blending and shared brick indices. Merge repeated occurrences of a probe before squaring. Start with one volume. Keep reflection normalization and specular visibility as separate validation metrics.
2. Let y[r] contain the nine basis values at the receiver normal. Accumulate a symmetric 9 × 9 matrix per probe, G[p] = Σr area[r] a[r,p]² y[r] y[r]ᵀ. The square follows from independent gather errors conditioned on a frozen cache. Correlated training error needs E. A probe above a floor should favor directions seen from an upward-facing surface.
3. For one direction and lighting state, let h be the nine RGB coefficients after [relighting](../GPUScene/Probes.cpp), including convolution exactly once. The target power is Σrgb hᵀ G[p] h. For paths with separable directional projection h = b(w) L, precompute bᵀ G[p] b at each guide bin using that probe's frame. Direct sky uses the visibility product matrix and needs its own projected response. Compare the bin approximation with a reference that evaluates G per sample. Use B2 when receiver support is missing.
4. Normalize within each probe for directional guiding. Preserve the total influence separately for later allocation across probes. A scalar importance attached to a probe alone cancels during PDF normalization. Retain the uniform component for unseen directions.

#### Receiver implementation

The [receiver survey](../Shaders/IProbeReceivers.h) traces 64 independent stratified geometry rays once from each valid, relocated probe. It keeps front-facing first hits on bake contributors inside the volume. The survey uses interpolated vertex normals and the same single-volume lookup as runtime, including the normal bias, masks, brick transitions and fallback to the parent. The result for probe p is its weight a at that receiver. Hits sample solid angle, so estimate area by distance² / max(0.05, cosine to geometric normal). This limits grazing outliers. Occluded surfaces and dynamic meshes are missing from this estimate.

For a separable contribution, the SH addition theorem gives the cosine-convolved L2 response up to a common factor. Let c be the dot product of the receiver normal and the guide bin's center direction. The response is K(c) = 1 + 2c + 5(3c² − 1)/8. Sum area × a² × K(c)² directly over the survey. This evaluates the matrix expression at the 64 bin centers without materializing G. Divide by the sum of area × a² and the isotropic mean of K² (127/48). As in B2, direct sky uses radiance along the ray as an approximation to the full sky visibility product.

Blend this factor with one using strength 0.85 × min(1, Σ a²). The sum here measures interpolation support across the 64 observations, independent of the area conversion. Very weak support fades back to Relit. Multiply B2's cumulative second moments by the resulting factors before smoothing and rebuilding each CDF. The 25% uniform mixture, per-path density correction and equal path weights are unchanged. B3 adds 272 bytes of scratch per active probe (544 KiB per full chunk) plus a temporary upload of the volume's topology. No new runtime textures or FAPV fields are required.

#### Receiver results on RTX 5060

Use the fixed classified layouts, six lighting states and DSC budgets from B2. Evaluate linear diffuse RGB **at surfaces**. Interpolate decoded SH using the volume's normal bias, trilinear weights and valid corners, then clamp negative RGB. The reference averages two independent uncached uniform 131072-path fields at the same layout (seeds 81 and 82). This measures integration error within a given field representation. It excludes runtime atlas quantization, SH truncation error against ground truth, multi-volume blending and camera effects.

Rooms uses 62371 area samples on the main walls, floor, ceiling and partition faces. Also test an untrained moving receiver at 57344 points on a sphere of radius 0.48 m with seven center positions along its path. Lightwell uses 24371 in-volume samples drawn by triangle area on GI contributors. Receiver samples are independent of the bake. RMSE pools the six states. P95 is the 95th percentile over surface points of their six-state RMSE. Entries are medians over seeds 3, 7 and 11. Times are warm blocking bakes on a prepared scene, including DSC and the survey, excluding scene commit and file I/O. Rooms times use two rounds per seed. Each scene has an extra uniform run at a similar wall time.

| Surface set | Guide | Paths | RMSE | P95 | Bake ms |
|---|---|---:|---:|---:|---:|
| Rooms static | Uniform | 4096 | 0.008947 | 0.019650 | 35.35 |
| Rooms static | Relit | 4096 | 0.005855 | 0.012657 | 46.37 |
| Rooms static | Receiver | 4096 | 0.004342 | 0.009283 | 47.70 |
| Rooms static | Uniform | 8192 | 0.006541 | 0.014556 | 47.75 |
| Rooms sphere | Uniform | 4096 | 0.007428 | 0.015571 | 35.35 |
| Rooms sphere | Relit | 4096 | 0.005233 | 0.010998 | 46.37 |
| Rooms sphere | Receiver | 4096 | 0.005360 | 0.010947 | 47.70 |
| Rooms sphere | Uniform | 8192 | 0.005656 | 0.011971 | 47.75 |
| Lightwell | Uniform | 4096 | 0.004122 | 0.008159 | 71.89 |
| Lightwell | Relit | 4096 | 0.003665 | 0.007292 | 94.80 |
| Lightwell | Receiver | 4096 | 0.003616 | 0.007292 | 94.80 |
| Lightwell | Uniform | 6400 | 0.003375 | 0.006771 | 92.16 |

- The fixed emitter dominates Rooms. After subtracting the fixed-only response, static RMSE for Relit / Receiver / Uniform at 8192 was 0.001498 / 0.001275 / 0.001157. The moving sphere gave 0.001587 / 0.001823 / 0.001005. Uniform gave the lowest error in this comparison. Check the lighting difference as well as the combined image when choosing a guide for changing lights.
- At constant strength 0.85, Rooms static RMSE was 0.004379 and sphere RMSE was 0.005873. Reducing it to 0.50 gave 0.005074 and 0.005431. Fading with interpolation support retained the static improvement and cut the sphere regression relative to Relit from 12.2% to 2.4%. The fade was tuned on Rooms. Validate on additional moving receivers.
- Without DSC, 4096-path static RMSE for Relit → Receiver was 0.008044 → 0.006492 in Rooms and 0.004350 → 0.004292 in Lightwell. With DSC the median supported probe counts were 842/1108 and 1055/2091. A separate two-level Lightwell timing run with a 4480-probe cap produced 4452 probes and 47 bricks. Receiver took 190.81 ms versus 188.31 ms for Relit. Adaptive layout quality still needs a surface comparison.

### B4. Protecting difficult lighting states

**Retired experiment.** B2 improved noon in Lightwell but lost accuracy with the sun off. We tested fixed sky weights and group distributionally robust optimization (DRO) in a standalone harness. A single sky weight captured most of the benefit of optimizing six weights, and Uniform still gave lower pooled surface error at similar bake time. No B4 modes, calibrated weights or online multiplier updates ship in the baker.

#### Offline optimization

Using B2 without receiver weighting, we recorded RGB moments for 64 bins per probe at 32768 uniform paths per probe (seeds 3, 7 and 11). Each of six groups averaged the two B2 skies with the sun off or at one of five sun slots. For group s, the variance proxy V[s] averaged the second moment divided by candidate density over probes and bins, then subtracted the average squared probe mean. U[s] is the same quantity under Uniform. This model assumes independent paths and a frozen DSC.

- **B4a** added a scalar multiple of sky-only power to [B2](../Shaders/IProbeGuide.h). **B4b** minimized the largest variance relative to signal energy. This can still regress against Uniform on dim skies.
- **B4c** minimized mean variance over the five solar groups subject to V[s] ≤ U[s] in all six groups. The CPU solved for six nonnegative Lagrange multipliers shared across the volume. Each probe normalized the square root of the reweighted moments with a minimum density of 0.25 relative to Uniform. Only the sky-only constraint was active. Its extra power coefficient ranged from 1.637 to 1.655 across seeds.
- A separate minimax control minimized the largest V[s] / U[s]. Optimizing one sky weight gave 0.797 versus 0.770 for all six weights, about 1.8% additional reduction in predicted worst RMSE. With the baker's smoothing and 25% uniform mixture, the scalar optimum was about 3.62. These coefficients are specific to Lightwell.

Checking a constraint on the same samples used to fit the distribution was optimistic. With 64, 256 and 1024 pilot paths, the smoothed sky-weight fit predicted a worst ratio near 1.0. The remaining samples gave 1.150, 1.037 and 1.009. Even the full pilot's constrained PDF, frozen and replayed on the GPU, regressed by up to 9.52% in surface RMSE on the original 136-state grid. The proxy omits stratification, shared cache errors and receiver reconstruction.

#### Feedback gather on RTX 5060

The GPU kept the calibrated group weights fixed and updated each probe's direction PDF during gather. We used the B3 Lightwell layout, DSC budget, 24371 surface points and uncached reference. A second grid paired eight new sky gradients with the sun off and 16 intermediate solar angles each. For each state we took median surface RMSE over seeds 29, 37, 47, 53, 61, 71 and 83. Pooled RMSE is the RMS of those 136 medians. Worst change is the largest per-state percentage change from Uniform 4096. Times include DSC and gather and exclude offline calibration.

| Guide | Paths | Pooled RMSE | Worst change | Bake ms |
|---|---:|---:|---:|---:|
| Uniform | 4096 | 0.005600 | 0.00% | 71.85 |
| B2 Relit | 4096 | 0.004881 | +12.66% | 93.01 |
| B4a sky weight 3.62 | 4096 | 0.005057 | −1.57% | 92.79 |
| B4b relative variance | 4096 | 0.004966 | +12.13% | 93.17 |
| B4c constrained fit, sky weight 1.65 | 4096 | 0.004940 | +3.97% | 93.68 |
| Six-group minimax variance ratio | 4096 | 0.005034 | −0.56% | 92.53 |
| Uniform | 6400 | 0.004694 | −10.93% | 91.07 |

Negative worst changes apply to the state medians only. One seed with sky weight 3.62 still regressed by 10.96%. The study covered one fixed layout and static receivers.

#### Stage-split shader timings on RTX 5060

Splitting `ECSProbeTrace.slang` into dedicated placement (`_Setup`), DSC (`_Cache`), one-dispatch receiver survey (`_Receiver`), active guide training (`_Transport` / `_Relit` before the final checkpoint) and frozen-guide gather (`_Guide` after the final checkpoint), while trimming gather `groupshared` below 12 KiB, preserved exact uncached outputs and identical 6-digit surface RMSE while cutting warm bake times on the same RTX 5060 setups to:
- **Rooms** (1108 valid probes, DSC 2048): `Uniform 4096` `35.35 → 25.47 ms`, `Relit 4096` `46.37 → 27.23 ms`, `Receiver 4096` `47.70 → 27.48 ms`, `Uniform 8192` `47.75 → 34.43 ms`.
- **Lightwell** (2091 valid probes, DSC 2048): `Uniform 4096` `71.89 → 64.33 ms`, `Relit 4096` `94.80 → 65.99 ms`, `Receiver 4096` `94.80 → 65.63 ms`, `Uniform 6400` `92.16 → 83.51 ms` (two-level adaptive 4452 probes: `Relit` `190.5 → 149.8 ms`, `Receiver` `196.6 → 158.4 ms`).

#### Deferred performance work

- Sample the first direction and sun slot jointly.
- Allocate paths across probes using receiver influence and estimated error per millisecond. Section E records the related training and gathering proposal.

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

**Deferred.** The following design remains untested.

Extend [MapProbes and MeasureProbes](ProbeBake.cpp) beyond DC per probe. For a scalar cache error shared by probes p with first-hit weights h[p,c] and receiver weights w[p], its variance contribution is (Σp w[p] h[p,c])² Var[cell c]. Combine weights before squaring. Treating each lookup as independent can underestimate the error. Generalize to signed SH and relighting before using this approximation to allocate work.

Estimate the reduction in final receiver error per millisecond from another block of cell training or probe gathering. Use an independent pilot to allocate training, freeze the cache, then gather. Repeated gathers with fixed and independently retrained caches should separate sampling noise from shared training error. Compare to an uncached reference to expose spatial bias that more samples cannot fix.

## Background

[Silvennoinen and Sloan, 2019, §§2.2–2.5](https://arisilvennoinen.github.io/Publications/ray_guiding_For_production_lightmap_baking_author_version.pdf) describe iterating the final gather guide and combining estimates. Their clustered directional quadtree differs from the fixed grid used here. [UberBake, §4.2](https://cs.dartmouth.edu/~wjarosz/publications/seyb20uberbake.pdf) uses that technique for the base bake and separate guides for doors.

[Neighborhood transfer](https://cseweb.ucsd.edu/~ravir/6998/papers/p527-sloan.pdf) and [Quantum Break](https://advances.realtimerendering.com/s2015/SIGGRAPH_2015_Remedy_Notes.pdf) establish volumetric relighting precedents. [Variance-aware path guiding](https://doi.org/10.1145/3386569.3392441) motivates the RMS target. [Adaptive Dynamic GI](https://sayan1an.github.io/pdfs/adgi.pdf) allocates probe updates over space and direction. [Spatial MIS for real-time irradiance probes](https://doi.org/10.1109/TVCG.2026.3669877) shares intersections. The research question here is whether a lighting ensemble and downstream receiver error can guide the bake of reusable transfer more efficiently.
