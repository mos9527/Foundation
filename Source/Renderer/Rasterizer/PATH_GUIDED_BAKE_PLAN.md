# Path guiding for baked lighting

This plan tracks four independent experiments. The starting point is the [lightmap guide](../Shaders/ILightmapGuide.h) in [the LM baker](LIGHTMAP_PLAN.md#diffuse-transport-and-sampling). [APV](APV_PLAN.md) still samples the full sphere uniformly. Keep the diffuse surface cache (DSC) frozen throughout final gather. All guide data lives in bake scratch memory. No asset format or runtime changes are needed.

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

## B. Per-probe iterative guiding

Test a world-space full-sphere guide per [probe](../Shaders/ECSProbeTrace.slang) before introducing sharing. Start with fixed budgets. Keep placement, the probe-to-cache survey, DSC refinement and probe visibility queries independent. Preserve full support under random rotations of the sampling sequence.

For PRT, learn from the transport coefficients. Balance fixed RGB, four sky bounce responses, the five sun directions and sky visibility. Account for the stochastic selection and scaling of the sun slot. Check L0, L1, L2 and sky visibility separately under several relighting conditions. The current DC-based gather RSE cannot by itself establish directional accuracy.

## C. Sharing across probes

Compare B with guides pooled within a brick or cell. Use spatial proximity and visibility to reject neighbors across walls. Test doors, thin surfaces, coarse-to-fine transitions and small sky openings. Measure the effect on early learning and the worst local errors as well as average error. Share directional statistics only.

## D. Minibatch Monte Carlo

Keep guide learning fixed and compare ordinary path averaging with per-receiver inverse-variance weighting of estimates from successive rounds. Measure fireflies and local and global bias. Weights estimated from the same samples as the mean can introduce bias. Compare independent weight estimates and the published luminance correction before adopting any weighting scheme.

## Background

[Silvennoinen and Sloan, 2019, §§2.2–2.5](https://arisilvennoinen.github.io/Publications/ray_guiding_For_production_lightmap_baking_author_version.pdf) describe iterating the final gather guide and combining estimates. Their clustered directional quadtree differs from the fixed grid used here. [UberBake, §4.2](https://cs.dartmouth.edu/~wjarosz/publications/seyb20uberbake.pdf) uses that technique for the base bake and separate guides for doors.
