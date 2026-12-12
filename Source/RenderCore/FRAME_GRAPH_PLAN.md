# Frame graph compilation and Vulkan memory aliasing

Compile the fixed parts of a view's render graph once in `Renderer::EndSetup()`. Each frame, resolve the physical resources and synchronization values that depend on that frame, then let recording jobs read the compiled plan concurrently. Preserve graphics and async compute overlap. Memory placement must never introduce a new cross-queue wait.

## Delivery order

| Phase | Compile during setup | Resolve during execution |
| --- | --- | --- |
| [P1](#p1-compile-queue-submissions) | Group signals, waits and destination stages | Timeline bases, external synchronization and boundary waits |
| [P2](#p2-compile-transitions) | Pass barriers and group transitions | Physical handles and state at frame boundaries |
| [P3](#p3-analyze-resource-lifetimes) | Resource lifetimes on both queues | No lifetime analysis |
| [P4](#p4-plan-vulkan-allocations) | Validated placements, including nonzero offsets | Keep independent allocations until P5 |
| [P5](#p5-compile-alias-barriers) | Memory dependencies between occupants of each allocation | Resolve the previous frame's final occupants |
| [P6](#p6-reuse-temporal-storage) | Placements and transitions for both temporal slots | Select the active slot and preserve its history |
| [P7](#p7-integrate-fsr-31) | Classify FSR scratch and history by SDK resource ID | Match SDK bindings to the graph's temporal roles |

P1 and P2 can ship with aliasing disabled. P3 and P4 produce a plan that can be checked against the existing allocator. P5 enables sharing for ordinary transient resources. P6 extends it to eligible history pairs.

## Implementation status

P1 through P7 are implemented. Graph-owned contents are frame-local by default. `RendererDesc::transientMemory` defaults to `Auto` and `RendererDesc::aliasTemporal` defaults to true. Set the latter to false to reserve history slots while retaining frame-local aliasing.

* **P1**. `CullPasses()` keeps live readers ahead of overwrites. `CompileSynchronization()` reduces waits to one ordinal on the opposite queue. For queue `q`, the frame base is `frame * groupCounts[q]`. A wait ordinal of zero selects the previous tail, and an absolute wait value of zero skips the wait. Acquisition belongs to the first group that uses the image. Presentation belongs to the last graphics group.
* **P2**. The same traversal compiles per-pass and group-exit batches. A layout change from graphics to compute can run at the last graphics use if there are no outstanding compute accesses. The main thread resolves boundary slots before recording. Workers fill in the incoming scopes and layout from immutable submitted state. `EndExecute()` commits the final states after submission.
* **P3**. `AnalyzeLifetimes()` publishes a vector clock at each group signal. [ResourceLifetime::EndsBefore](Renderer.hpp) compares logical uses, including graphics pre-transitions. The scalar range remains available for diagnostics. Temporal roles have separate use clocks.
* **P4**. [AllocateResources](TransientMemory.cpp) queries the Vulkan requirements, builds both greedy plans and checks every placement against the physical allocation and the other occupants. `Auto` selects the smaller valid plan, preferring zero offsets on a tie. An alias creation failure gives that object its own allocation before views and descriptors are created. The editor shows allocation totals under **Memory → Render Graph**. The resource inspector reads logical metadata without retaining image views.
* **P5**. For each overlapping byte range, the compiler includes earlier occupants in this frame and later occupants from the previous frame. It combines their scopes into one memory barrier per affected pass at the first use on each queue. The existing timeline waits cover the other queue. Aliased images start each execution with discarded contents. No new timeline waits are introduced.
* **P6**. Eligible histories keep two physical allocations. Scratch can borrow the idle part of either role's lifetime. The graph prebuilds both bindings for each borrower and selects the matching objects, views and descriptor sets by frame parity. On a tie the planner prefers exclusive history, then zero offsets.

## Resource contract

The graph owns logical handles for the lifetime of the renderer. The lifetime of the **contents** determines when the compiler can reuse memory. Passes must declare every access, including indirect reads, attachment loads and copies. A declared UAV write alone cannot prove that the shader initializes every pixel.

| API or use | Content lifetime | Placement |
| --- | --- | --- |
| `CreateResource(name, desc)` | First initialization through the last declared use in one frame | Transient by default |
| `CreatePersistentResource(name, desc)` | Across graph executions, including in-place updates | Exclusive |
| `CreateTemporalResource(name, desc)` | `Current()` produces the next frame's `Previous()` | Two slots with optional reuse outside the protected interval |
| `ImportResource(name, ptr)` | Caller controls storage and lifetime | Never alias or free the backing in the graph |
| Exported views, swapchain images, CPU uploads and readbacks | Through the external consumer's completion | Keep separate from transient storage |

[Renderer.hpp](Renderer.hpp) accepts both `ImportResource` and legacy pointer imports through `CreateResource`. RenderCore keeps pure first reads out of the candidate set. A pass that loads existing contents during a read/write operation, skips initialization, or exports a result must explicitly preserve that resource. The RHI supplies physical allocation requirements.

## P1. Compile queue submissions

1. Finish culling, same-depth ordering, presentation ordering and group formation in [Renderer.cpp](Renderer.cpp) before computing waits. Assign each group a queue-local signal ordinal starting at one. Keep timeline arithmetic 64-bit.
2. Distinguish submission order from device synchronization. `OrderPassSubmission()` keeps the producer live and orders submissions only. `BindPass()` and resource hazards can require waits. Preserve the intended overlap between RT direct lighting and [SSR/SSGI](../Renderer/Rasterizer/RTScreenLighting.cpp).
3. Walk the final schedule. Track writers and outstanding readers per buffer, acceleration structure and image subresource. Cover read-after-write, write-after-read, write-after-write and layout changes. Reduce required signals to the greatest value per source timeline and union the affected destination stages. Keep same-queue dependencies for P2. Include graphics transitions executed on behalf of compute.
4. Store relative waits as a source queue, frame offset, signal ordinal and stage mask. Preserve the existing previous-frame wait policy initially. Skip nonexistent previous frames. Resolve swapchain acquire, present and external `EndExecute(waitQueues)` dependencies at runtime. Finalize masks after the relevant pass stages are known.
5. Remove the scheduler's dependency on `TrackedPass::frameExec`. The previous implementation read it on the main thread while a recording worker could still be writing it. A live producer's group and frame come from the schedule. A worker's progress must never select the frame to wait for.

**Verify** with graphics only, distinct graphics and compute queues, a fork/join, several producers on one timeline, and an explicit dependency without a shared resource. Delay the producer's recording job. Wait values and scopes must be independent of thread count and recording order. Check the first frame, subsequent frames and timeline recreation.

## P2. Compile transitions

Use [RHICommandList::TransitionDesc](../RHICore/Command.hpp) as the stored description. Keep a logical resource handle alongside it. Compile ordered batches at pass entry and group exit. Keep barriers inside [FSR](../Renderer/FSR.cpp) and [NRD](../Renderer/PathtracerDenoiser.cpp) dispatch loops under the pass's control.

* **Static transitions.** When the preceding state is known, emit the complete descriptor once. Preserve write hazards even if the layout stays unchanged. Merge adjacent subresources only when all synchronization fields and placement in the command stream agree. Skip empty batches.
* **Boundary transitions.** For a first use with an unknown incoming state, store the desired state and where to issue the transition. Resolve it against the actual physical slot before dispatching recording jobs. Track the last submitted state per physical subresource, including the acquired swapchain image. A new image, a reused history slot and a previously presented image can all enter the same pass differently.
* **Graphics pre-transitions.** Move the current `Graphics Pre Compute` look-ahead and deduplication into the compiler. Pair each prepared transition with its consumer and required wait. Include the transition itself in the lifetime analysis. Keep state-dependent cases in the boundary list. Resolve them before their first possible execution.

For example, a G-buffer's transition from render target to shader read is fixed. Its transition *into* the render target can start from an undefined layout or a previous frame's shader-read layout. Only that entry needs a boundary decision. Invalidating history changes whether its contents are usable and does not reset the physical layout.

**Verify** by comparing compiled and current transition traces per subresource with independent allocations. Account for equivalent merged ranges. Exercise first use, repeated reads, consecutive writes, independent mips, graphics-to-compute depth reads, headless execution, nonsequential swapchain acquisition and resize. Workers must only read the resolved plan. Measure the removal of the serial `Pre-transition` scan and per-pass scratch lists.

## P3. Analyze resource lifetimes

Keep the scalar ordinal range for diagnostics. Use a [vector clock](https://cs-www.cs.yale.edu/homes/aspnes/classes/465/notes.pdf#page=84) for placement. The queue components count ordered events within a frame. Timeline signal ordinals count submissions. Keep those units separate.

1. At group entry, merge the clocks published by the groups that its waits actually cover. Use a component-wise maximum. A submission-only edge contributes nothing. If a wait's stage scope cannot establish the required ordering for an access or layout transition, exclude that ordering from the proof.
2. Within a group, tick the local component once per ordered event, including any separate pre-transition. Save the clock immediately before and after the tick. Publish the final clock at the group's signal. Same-queue order identifies where P5 can place a barrier. Submission order alone gives no memory dependency.
3. For each resource, reduce all of its access events component-wise. Initialize `before` to infinity and `last` to zero. Exclude unused resources.

```text
before[R] = min(event.before for every access to R)
last[R]   = max(event.after  for every access to R)

endsBefore(A, B) = all(last[A] <= before[B])
canShare(A, B)   = endsBefore(A, B) or endsBefore(B, A)
```

This generalizes Yuwen Wu's single-start test in [GPU Zen 3](https://www.amazon.com/dp/B0DNXNM14K), “Resource Management with Frame Graph in Messiah”, §§5.3–5.5. Independent first writes to different mips can have different predecessors. Taking the minimum across all incoming clocks keeps only dependencies common to every access. One queue reduces to ordinary half-open intervals.

**Verify** against an independent reachability check on small generated graphs. Check that every use of A precedes every use of B or vice versa. Include same-pass conflicts, incomparable branches, multiple readers, disjoint mip writers, submission-only edges, early layout transitions and the fork/join in Figure 5.1. Repeat with async compute disabled.

## P4. Plan Vulkan allocations

**Audit existing lifetimes before enabling reuse.** Preserve [progressive PT](../Renderer/ProgressivePathtracer.cpp) accumulation and adaptive state, including depth and instance IDs when paused or skipping converged pixels. Preserve [SHARC](../Renderer/RealtimePathtracer.cpp), NRD's permanent pool, FSR's private history and the [probe surface cache](../Renderer/Rasterizer/ProbeBake.cpp). Reset [SPD counters](../RenderUtils/CSMipGeneration.hpp) every execution or make them persistent. Keep live outputs and persistent producers reachable during culling.

Keep the [viewport image](../../Editor/View.cpp) alive for ImGui, including outstanding submissions. Remove arbitrary intermediate texture previews from [Editor diagnostics](../../Editor/Diagnostics.cpp) so they cannot extend every candidate's lifetime. Keep graph inspection, timing, picking, capture, metering and memory statistics.

1. Extend [RHIDevice](../RHICore/Device.hpp) to query actual size, alignment, memory type bits and dedicated allocation requirements for [buffers](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetDeviceBufferMemoryRequirements.html) and [images](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetDeviceImageMemoryRequirements.html). Use the same creation flags, usage and queue families at query and creation. Exclude incompatible or dedicated-only resources. Initially separate buffers from optimal images and exclude externally addressed or host-visible allocations.
2. Stable-sort eligible resources by descending size with a deterministic handle tie-break. Build two plans using the same compatibility checks. The restricted plan uses offset zero. The offset plan visits compatible allocations in order, merges byte ranges occupied by conflicting lifetimes and chooses the best fitting aligned hole in the first allocation that fits. Create a new allocation if none fits.
3. Validate every range against its allocation size, binding alignment and common memory type. Reject overlapping byte ranges unless P3 proves ordered lifetimes. Compare the sums of physical allocation sizes for the two plans. Prefer the smaller valid plan and use offset zero on ties. Greedy packing can regress when it has more placement choices.
4. Prepare the [Vulkan resource backend](../RHIVulkan/Resource.cpp) for [VMA aliasing](https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/resource_aliasing.html). Allocate shared backing with `VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT`. Pass allocation-relative offsets, check creation results and retain the backing until all aliased objects and retained views have retired. Count each backing once. Fall back to independent storage for failed placements before publishing descriptors.

**Verify** using a 64 MiB resource followed by two simultaneous 32 MiB resources. With compatible requirements the restricted plan needs 96 MiB and the offset plan needs 64 MiB. Test alignment gaps, incompatible type masks, dedicated requirements, tied sizes, allocation failure and teardown. Report logical bytes, planned bytes for both strategies and actual allocation bytes separately. Use independent allocations for live rendering until P5.

## P5. Compile alias barriers

After placement, process each allocation in execution order. For every occupant collect earlier occupants whose byte ranges intersect it. A pairwise scan within each allocation is sufficient initially. Preserve all relevant source access scopes, including outstanding readers on both queues. A later writer alone cannot stand in for every reader.

* Reduce predecessors into synchronization requirements at each first use. Preserve the ordering between making old writes available, transitioning the incoming image and accessing it. Add an explicit memory barrier operation to the RHI where the old and new objects differ. Discard invalidated image contents and transition from `Undefined` before reuse. Follow the Vulkan rules for [aliasing](https://docs.vulkan.org/spec/latest/chapters/resources.html#resources-memory-aliasing) and [layout transitions](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-image-layout-transitions).
* Verify cross-queue coverage against P1, including the earliest transition that can touch the new occupant. Reject a placement if it would need an additional cross-queue wait. Preserve the last-to-first dependency on every reused byte range across frames in flight. Resolve that edge through P2's boundary handling.
* Commit the validated plan before creating views and descriptors. Keep independent, zero-offset and offset modes available for comparisons. A failed handoff proof must leave a valid independent allocation path.

**Verify** a split and join across queues, partial overwrites with an untouched tail, a read on each queue followed by a write, and a frame wrap with more than one frame in flight. Compare deterministic readbacks across all three modes. Require clean Vulkan synchronization validation and independently check physical range conflicts.

## P6. Reuse temporal storage

[Hi-Z](../Renderer/Rasterizer.cpp) and [TAA](../Renderer/Rasterizer/TAA.cpp) use explicit history pairs. Each slot can lend its entire allocation or an aligned byte range. Only frame-local resources may borrow. Imported resources, SDK-private history, in-place accumulation and pairs with a missing producer for any previous read remain exclusive.

1. Copy the two logical lifetimes into [the planner](TransientMemory.cpp). Set `Previous.before` to zero and `Current.last` to infinity. This preserves the actual vector clocks for diagnostics. A borrower must end before the first current write or begin after every previous read. A submission-only edge cannot prove that ordering.
2. Seed the packing pass with two distinct allocations per eligible pair. Compare the validated plans with and without these slots, each at zero and unrestricted offsets. Require a strict saving before enabling history reuse. The extra passes keep the same worst-case complexity.
3. The two allocations have identical requirements. On odd frames swap each allocation together with all its occupants, preserving every range and order check. Create both aliases before publishing either. If either creation fails, allocate that resource independently. The [renderer](Renderer.cpp) selects the prebuilt bindings by frame index even when the number of frames in flight is odd.
4. Carry the submitted physical state across the protected `Current → Previous` boundary. At the other boundary, merge the prior previous readers and overlapping late scratch into the source scopes for early scratch and the next current write. Existing timeline waits cover the remote queue. Camera cuts invalidate the history value without changing parity. Restarting the swapchain at frame zero resets both history slots' submitted states.

```text
                         frame f                     frame f + 1
physical slot A    early scratch → Current  ──────→  Previous → late scratch
physical slot B    Previous → late scratch  ──────→  early scratch → Current
                   ↑ read before reuse               ↑ discard before reuse
```

**Verify** first-frame history, both parity transitions, several complete cycles, camera cuts, invalidation, resize and graph replacement. Check that a saved history value survives until its actual last reader. Compare memory and image results with P5 using exclusive temporal slots.

## P7. Integrate FSR 3.1

The [FSR backend](../Renderer/FSR.cpp) declares the upscaler as one graphics-queue pass. The graph can reuse storage before and after that pass. FSR owns the barriers between its internal jobs.

* Five uninitialized SDK scratch images marked aliasable and three shared inputs use frame-local storage. Prepare Inputs writes dilated depth and motion vectors. The SDK clears reconstructed previous depth and the SPD mip chain on every dispatch.
* `NewLocks` needs its own allocation despite the aliasable flag. Prepare Reactivity writes sparse pixels. Accumulate reads the full image and clears it for the next frame. Initialize it to zero on first use.
* Internal upscaled color and luma history each use a temporal pair. The SDK reads slot 1 on its first dispatch. Exchange the two binding records after every dispatch, including a reset, so the graph controls physical parity. Accumulation and luma remain private because the SDK clears both slots during initialization.

**Verify** with `ExampleRenderer_Probes --test` in a build with FSR enabled. [CheckFSRHistory](../../Examples/Renderer/Probes/Checks.cpp) compares the linear HDR output of independent and automatic placement across eight frames with three in-flight slots, projection jitter and a history reset on frame index 3.

## Integration checks

Build `Foundation_RenderCore`, `Foundation_RHIVulkan`, `Editor` and `ExampleRenderer_Probes`. Run the [headless probe checks](../../Examples/Renderer/Probes/Checks.cpp) with `ExampleRenderer_Probes --test`. Exercise raster with GTAO and TAA, progressive PT with pause and adaptive sampling, and realtime PT with NRD and FSR where available. Repeat representative cases with async compute on and off and with zero and multiple recording workers.

Capture the same scene, extent, features and frame sequence for each comparison. Record setup time, steady-state CPU scheduling and recording time, GPU frame time, timeline waits, barrier counts, graph allocation bytes and VMA block bytes. Compare actual outputs as well as validation reports. Record measured results here as each phase lands.

### 2026-12-12 · P0 through P3

Windows x64 Release, Radeon RX 9070 XT, Vulkan SDK 1.4.363.1. The P0 baseline enables nonuniform sampled-image indexing when supported and supplies the missing BLAS scratch access masks. Set `VK_LAYER_VALIDATE_SYNC=1` for the test process. Check the log for validation errors even when the executable exits successfully.

* `ExampleRenderer_Probes --test --capture=probes.png` passed with zero validation errors. The 800 × 450 capture differed from P0 at 27 pixels by at most one 8-bit code value per channel. The SSR/SSGI trace had no current-frame wait on RT direct lighting. Its resolve waited for compute signal 4.
* [Frame graph checks](../../Examples/Renderer/Probes/Checks.cpp) compared 3,072 ordered lifetime pairs across 12 generated graphs with independent transitive closure. Transfer readbacks passed for five frames in each combination of async compute on or off and zero or four recording workers. The checks include a delayed producer, independent mip writers, a graphics pre-transition, a join, a subsequent overwrite and temporal invalidation.
* `ExampleRenderer_Probes --reference --samples=16 --capture=reference.png` completed four progressive frames with zero validation errors.
* A separate hidden-window test presented 12 frames with a three-image swapchain and recreated it after six frames. Synchronization validation reported `PRESENT_AFTER_WRITE`. A control program bypassing the graph reproduced the report. The Vulkan API trace showed an extra render pass and a submission with no wait or signal semaphores between the renderer's final signal and present. The source of that submission remains unconfirmed. Keep presentation validation open.

The capture comparison checks output correctness. Per-subresource trace equivalence and CPU/GPU performance measurements remain open.

### 2026-12-12 · P4 and P5

Windows x64 Release on the same Radeon RX 9070 XT. `Foundation_RenderCore`, `Foundation_RHIVulkan`, `Editor` and `ExampleRenderer_Probes` built successfully. Run a fresh process per configuration from the build's `bin` directory. The [Probes preview](../../Examples/Renderer/Probes/Preview.cpp) runs raster with async compute, RT direct lighting, screen-space reflections and NRD. Indirect diffuse lighting comes from probes. The captures below use the fifth frame.

```powershell
$env:VK_LAYER_VALIDATE_SYNC = '1'
foreach ($width in 1920, 2560, 3200, 3360, 3456, 3840) {
    foreach ($mode in 'independent', 'zero', 'auto') {
        .\ExampleRenderer_Probes.exe "--width=$width" --frames=5 "--memory=$mode" "--capture=probes-$width-$mode.png"
    }
}
```

All sizes are MiB. The first three columns of measurements count **actual graph-owned allocation bytes** once per backing, including persistent storage and readback. The savings are relative to independent storage. The last column gives **all VMA blocks on device-local heaps** after graph setup in the same three modes, including allocations outside the graph. The device-local allocation deltas matched the graph savings byte for byte. Block sizes depend on heap capacity, fragmentation and the allocator's existing pools. Neither metric measures OS residency.

| Raster extent | Independent | Zero offset | Auto | Saved | Device-local blocks (independent / zero / auto) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1920 × 1080 | 245.81 | 209.00 | 191.49 | 54.32 (22.10%) | 352 / 352 / 352 |
| 2560 × 1440 | 418.29 | 354.54 | 315.16 | 103.13 (24.65%) | 608 / 608 / 608 |
| 3200 × 1800 | 661.22 | 560.03 | 506.96 | 154.26 (23.33%) | 864 / 608 / 608 |
| 3360 × 1890 | 718.35 | 609.16 | 552.28 | 166.07 (23.12%) | 864 / 864 / 608 |
| 3456 × 1944 | 753.75 | 637.75 | 578.24 | 175.51 (23.28%) | 864 / 864 / 864 |
| 3840 × 2160 | 898.58 | 762.64 | 668.57 | 230.01 (25.60%) | 1120 / 864 / 864 |

`Auto` chose nonzero offsets at every extent. At 4K, 10 of 16 alias objects used a nonzero offset, saving another 94.07 MiB over the zero-offset plan. Both plans avoided the same 256 MiB block. The three intermediate extents probe the next block threshold. At 3360 × 1890, only the offset plan avoided the extra block. Reversing the process launch order reproduced the result.

* The group traces, including queue, wait and signal ordinals, stage masks and pass lists, matched across allocation modes. The maximum absolute RGB difference from independent storage was one 8-bit code value. The headless runs reported zero Vulkan validation errors and zero allocation fallbacks.
* [CheckTransientMemory](../../Examples/Renderer/Probes/Checks.cpp) ran three frames using two in-flight slots. Graphics filled 64 MiB, compute used two simultaneous 32 MiB buffers, then graphics filled a new 64 MiB buffer. Excluding the 48-byte readback, independent, zero, offset and auto modes allocated 192, 96, 64 and 64 MiB respectively. Every readback matched. The lifetime, synchronization and probe checks also passed.
* At 1080p, `--no-async` saved the same 54.32 MiB. With `--gtao --taa` and async compute, five frames went from 310.81 to 255.24 MiB with device-local blocks falling from 608 to 352 MiB. The maximum RGB differences were again one code value.
* At 1080p, `--reference --samples=16` used 143.63 MiB in both modes. The progressive path tracer kept its accumulation storage exclusive and both captures matched exactly.

These runs cover headless rendering. Presentation validation, deliberate allocation failure, realtime PT with FSR, and the CPU and GPU cost of the new barriers remain open. These P5 measurements reserve both history slots exclusively.

### 2026-12-12 · P6

Windows x64 Release, Radeon RX 9070 XT, Vulkan synchronization validation enabled. The [Probes preview](../../Examples/Renderer/Probes/Preview.cpp) ran eight raster frames per process with GTAO, TAA and async compute. P5 shares frame-local allocations and reserves both history slots. P6 additionally lends idle history storage. Compare the three configurations from the build's `bin` directory.

```powershell
$env:VK_LAYER_VALIDATE_SYNC = '1'
foreach ($width in 1920, 2560, 3840) {
    $common = @("--width=$width", "--frames=8", "--gtao", "--taa")
    .\ExampleRenderer_Probes.exe @common --memory=independent "--capture=independent-$width.png"
    .\ExampleRenderer_Probes.exe @common --exclusive-history "--capture=p5-$width.png"
    .\ExampleRenderer_Probes.exe @common "--capture=p6-$width.png"
}
```

The first three measurements are actual graph-owned allocations in MiB. The percentage uses P5 as its denominator. The final column counts whole VMA blocks on all device-local heaps. The editor's **Memory → Render Graph** panel reports the number of alternating scratch resources and their estimated incremental savings.

| Extent | Independent | P5 | P6 | Saved over P5 | Alternating scratch resources | Device-local blocks (P5 → P6) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1920 × 1080 | 310.81 | 255.24 | 223.37 | 31.88 (12.49%) | 7 | 352 → 352 |
| 2560 × 1440 | 535.17 | 430.16 | 372.66 | 57.50 (13.37%) | 8 | 608 → 608 |
| 3840 × 2160 | 1158.08 | 923.57 | 796.07 | 127.50 (13.81%) | 8 | 1120 → 864 |

At 4K this saves 362.01 MiB (31.26%) from the independent baseline. The device-local allocation deltas match the incremental graph savings byte for byte. All three configurations had identical group traces. The maximum absolute RGB difference was one 8-bit code value. No headless run reported validation errors or allocation fallbacks.

* **Coverage.** Hi-Z alone gave no additional savings in Auto at these three extents. With GTAO and TAA, disabling async compute reproduced all three allocation savings. At 1440p, TAA alone saved the same 57.50 MiB as TAA with GTAO. Forcing zero offsets saved 58.44 MiB relative to P5 with zero offsets. Disabling ray tracing with TAA and GTAO saved 43.75 MiB over the corresponding P5 graph. NRD and FSR private history and in-place accumulation remain exclusive.
* **Regression checks.** [CheckTemporalAliasing](../../Examples/Renderer/Probes/Checks.cpp) tests buffers and images across eight frames, three in-flight slots, both queue configurations and invalidation on frame index 3. Each early and late scratch value and every valid previous value matched. [CheckTemporalExclusions](../../Examples/Renderer/Probes/Checks.cpp) checks unordered cross-queue use and missing mip producers. The complete Probes test suite passed. The editor built successfully.
* **Presentation.** A separate hidden-window test used three swapchain images and two rotating scratch textures. It recreated the swapchain after five frames, resizing from 1024 × 768 to 960 × 640. Readbacks matched for all five frames before the reset and seven frames after it. Synchronization validation still reported the previously observed `PRESENT_AFTER_WRITE` at presentation.

### 2026-12-12 · P7

Windows x64 Release, Radeon RX 9070 XT, synchronization validation enabled. Editor loaded a copy of [Lightwell](../../Editor/Manual/Examples/Lightwell/Lightwell.fndoc) in a fresh process for each run. Both builds used the P6 planner. The baseline retained all private FSR allocations. The table reports graph-owned MiB for the viewport at the same window size.

| Pipeline | P6 | P7 | Saved | Rotating scratch resources |
| --- | ---: | ---: | ---: | ---: |
| Raster | 376.62 | 316.80 | 59.81 (15.88%) | 9 |
| Realtime PT | 589.63 | 499.19 | 90.44 (15.34%) | 2 |

Both graphs ran FSR with zero allocation fallbacks. The separate headless 2560 × 1440 to 3840 × 2160 raster benchmark with GTAO saved 154.69 MiB (702.43 → 547.74 MiB). Disabling RT reduced the saving to 31.88 MiB. The headless regression suite passed without validation errors. Windowed runs still reported the P6 presentation hazard. The API trace showed an extra render pass after the engine signaled its render semaphore, and the presentation stack included RTSS even when its implicit Vulkan layer was disabled.
