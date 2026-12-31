Foundation {#mainpage}
===

[Foundation](https://github.com/mos9527/Foundation/) is a work-in-progress cross-platform rendering framework/renderer.

Foundation includes three bespoke renderers:
- The Progressive Path Tracer `PPT` *based* on [Physically Based Rendering:From Theory To Implementation](https://www.pbr-book.org/)
- The Continuous LOD Meshlet (Nanite-like) Rasterizer `RASTER`
- And the Real-time Pathtracer `RTPT` providing dynamic path-traced global illumination in real-time.

Please note that the Path Tracer is not a faithful recreation of PBRT - however heavily referenced against, with outputs extensively verified against results from [Blender Cycles](https://projects.blender.org/blender/cycles/) et al. `PT` outputs can be considered reference in this context.

Sample scene and resources can be found at https://github.com/mos9527/Foundation-Resources

### Foundation Editor

Start with the [Editor manual](Editor/Manual/Guide.md) to build a playable scene using the in-built Editor!

Learn how [nodes and components](Editor/Manual/Nodes.md) fit together, write a [Lua behaviour](Editor/Manual/Behaviours.md),
or build an [Editor tool](Editor/Manual/Packages.md). For character work, see [Animation and IK](Editor/Manual/Animation.md).
The [Lua reference](Editor/Manual/Lua.md) lists the calls available in each environment.

To generate scenes from scripts, see the [JSON scene format](Editor/Manual/SceneFormat.md) and
[batch import and scene cooking](Editor/Manual/BatchMode.md). Both guides use the same animated example project.

### Material Models
#### Principled Material
Layered PBR material interface based on the [OpenPBR model](https://academysoftwarefoundation.github.io/OpenPBR) (as seen in Blender's [Principled BSDF](https://docs.blender.org/manual/en/latest/render/shader_nodes/shader/principled.html)), offering full support with the exception of [3.8 Thin-film iridescence](https://academysoftwarefoundation.github.io/OpenPBR/#model/thin-filmiridescence)

<img src="https://raw.githubusercontent.com/mos9527/Foundation/refs/heads/dev/Images/blender-principled-bsdf-layers.svg" alt="Blender Principled BSDF" style="width:100%;max-width:100%;display:block;">

#### Principled Hair Material
[Principled Hair BSDF](https://docs.blender.org/manual/en/latest/render/shader_nodes/shader/hair_principled.html)'s Chiang single-scattering model implementation. Many bounces may be required to derive accurate hair scattering phenomena.

### Color Pipeline
- OCIO-based SDR & HDR color pipeline
- Linear BT.709 scene space (D65), converted to D60 via Bradford CAT and encoded as AP1
- ACEScct log-space encoding for grading and display transforms
- LUT-based output transforms for SDR/HDR — ACES 1.3, ACES 2.0, AgX, Standard (sRGB and PQ)
- 1-to-1 match with Blender OCIO output

### Path Tracer
- **Full Foundation Material support**
- Unidirectional megakernel integrator
- Energy conserving BSDFs with Cycles output parity 
- Sobol & PCG samplers
- Path-traced Subsurface scattering
- Path-traced Chiang Hair/fur shading
- Curve rendering for hair/fur, etc
- Importance sampled environment maps
- Anamorphic physical lens sampling in progressive PT
- A perspective camera’s focal plane appears while you adjust its **Physical lens** depth-of-field settings or drag the focus distance in the viewport. The guide disappears when the edit ends.
- Area, point, spot, and directional lights
- Context-dependent Light BVH sampling for analytical lights
- LightBVH for spatially aware light sampling
- Next Event Estimation for Emissive Triangles 

### Rasterizer
- GPU-driven mesh shader pipeline with hierarchical continuous LOD
- Two-phase meshlet occlusion culling
- Optional RT Shadows
- Camera-driven post-processing depth of field

### Realtime Path Tracer
- Very much WIP. For now.
- Basic PBR material support
- [SHARC](https://github.com/NVIDIA-RTX/SHARC) integration
- Perspective and orthographic tracing with camera-driven depth of field after denoising.
- NVIDIA NRD RELAX denoising for diffuse and specular radiance. Camera motion in static scenes can reuse history. Transmissive materials use their IOR and roughness for Fresnel reflection and refraction. RELAX filters both in the specular AOV using the motion of the glass surface. Visible emitters and background pixels use their traced radiance.
- Realtime PT defaults to **Checkerboard, half height** when RELAX is enabled. It samples diffuse and specular lighting on opposite alternating cells, skips every other lighting row, and filters at half height. In **Render Properties → Denoising → Lighting samples**, choose **Full resolution** for the finest lighting detail, **Checkerboard** to filter at full resolution with alternating samples, or **Quarter resolution** to sample and filter on a half-width, half-height grid. Primary visibility, picking, and material remodulation use the viewport's render resolution in every mode.

Examples
---
`ExampleRenderer_Dynamic` builds a scene with `GPUScene` and animates its geometry. The smaller examples cover the RHI, compute shaders, and Dear ImGui.

These be found in <a href="examples.html">The Examples</a> directory.

Other sister projects include:
- https://github.com/mos9527/Foundation-SM64

Building
---
Foundation requires CMake 3.26 or newer and a C++20 compiler.

Foundation declares most dependencies with [`FetchContent`](https://cmake.org/cmake/help/latest/module/FetchContent.html). See the [third-party build notes](ThirdParty/README.md) for details.

Foundation uses the host [Slang compiler](https://shader-slang.com) to build shaders, including NVIDIA NRD. CMake finds `slangc` on `PATH` or in the Vulkan SDK. To select a specific installation, pass `-DSLANGC_EXECUTABLE=/path/to/slangc` when configuring.

Install Python 3.8 or newer on the build host. The [fragment input fixup](Source/slangc_per_primitive.py) uses only the standard library. Packaged applications do not need Python.

The [Vulkan backend](https://github.com/mos9527/Foundation/tree/dev/Source/RHIVulkan) requires the [Vulkan SDK](https://vulkan.lunarg.com/).

CMake 3.30 or newer enables NRD by default. CMake builds the RELAX and clear shader variants directly with `slangc` and packages them in `Data/Shaders` alongside Foundation's shaders. Configure with `-DFOUNDATION_WITH_NRD=OFF` to build the realtime path tracer with raw diffuse and specular output.

### Windows
You can build, and debug the app with [Visual Studio's CMake intergration](https://learn.microsoft.com/en-us/cpp/build/cmake-projects-in-visual-studio?view=msvc-170#ide-integration). Or with any alternative CMake workflow of your choice.

The Vulkan SDK installer should take care of most, if not all the setup for you.

CI Builds are provided for this platform. You can get them from [nightly](https://nightly.link/mos9527/Foundation/workflows/build/dev)

### Linux
Refer to https://docs.vulkan.org/tutorial/latest/02_Development_environment.html#_linux_2 for setting up the Vulkan SDK on Linux.

- Arch Linux
```bash
# Enable [extra-testing] in /etc/pacman.conf for the latest validation layers et al
sudo pacman -S vulkan-validation-layers vulkan-tools vulkan-radeon vulkan-headers
```

### macOS
Install the official [Vulkan SDK](https://vulkan.lunarg.com/) PKG, and expect things to just build through CMake as usual.

### Android
Open `Android/` as a project in Android Studio ~~and suffer~~ - that should (hopefully) be enough.

Notes on example selection - for CI and Android only select examples are built. These are populated by:
```bash
python Scripts/GenerateExamples.py
```

### Building from command line
Binary artifacts will be located in `build/bin/`.

```bash
mkdir build
cd build
cmake ..
cmake --build . -j8
```

### Build Options
The following CMake options are available:

| Option | Description | Default |
|--------|-------------|---------|
| FOUNDATION_NO_EXCEPTIONS | Build without exceptions | ON |
| FOUNDATION_RHIVULKAN_VALIDATION_LAYER | Build with Vulkan Validation Layer enabled | ON |
| FOUNDATION_WITH_ASAN | Build with Address Sanitizer enabled | OFF |
| FOUNDATION_WITH_TSAN | Build with Thread Sanitizer enabled | OFF |
| FOUNDATION_WITH_PROFILING | Build with profiler (Tracy) enabled | ON |
| FOUNDATION_WITH_EXAMPLES | Build examples | ON |
| FOUNDATION_WITH_JOLT_EXAMPLES | Build examples that require Jolt Physics | OFF |
| FOUNDATION_OS_ALLOCATOR | Build with OS allocator, instead of using `mimalloc` | ON |

- NOTE: On MinGW GCC, you might need `-DFOUNDATION_OS_ALLOCATOR=ON` to use the OS allocator should you encounter crashes into `ntdll!RtlFreeHeap`.

Toggle these options with `-D<OPTION>=ON/OFF` when running `cmake ..`, e.g. `cmake -FOUNDATION_WITH_ASAN=ON ..`

[CMake Unity Builds](https://cmake.org/cmake/help/latest/prop_tgt/UNITY_BUILD.html) are supported, and can be enabled with `-DCMAKE_UNITY_BUILD=ON` when running `cmake ..`.


Third party
---
### Core
- https://github.com/microsoft/mimalloc.git
- https://github.com/fmtlib/fmt.git
- https://github.com/gabime/spdlog.git
- https://github.com/wolfpld/tracy.git
### Math
- https://github.com/g-truc/glm.git
### RHIVulkan
- https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
### Renderer and examples
- https://github.com/nothings/stb.git
- https://github.com/zeux/meshoptimizer.git

Debugging
---
### Vulkan
- [VVL Timeline resource tracking](https://github.com/KhronosGroup/Vulkan-ValidationLayers/issues/2441) has been an issue - though should be resolved
by [now](https://github.com/KhronosGroup/Vulkan-ValidationLayers/pull/10316). Always update the SDK to the latest version.
- [RenderDoc](https://renderdoc.org/) is generally enough for most debugging tasks.
- Though some esoteric issues would eventually require HW specific tools for accurate timing and performance metrics.
  - [NSight™ Graphics](https://developer.nvidia.com/nsight-graphics) for NVIDIA GPUs
  - [Radeon™ Developer Tool Suite](https://gpuopen.com/news/introducing-radeon-developer-tool-suite/)

### GPU crash dumps
The Editor saves the SPIR-V it submits to Vulkan in `Cache/ShaderBinaries` beside the executable.
In Nsight Graphics, add that directory under **Tools → Options → Search Paths → Shader Binaries** and reload symbols.
Binding relocation can give one shader several binaries. Each filename includes a content ID so older versions
remain available across runs. Keep the directory with any dumps you need to investigate before deleting a build.
Other applications can call `PipelineCache::EnableShaderBinaryDump(directory)` before their first shader lookup.


TODOs
===
Framework
---
We use Vulkan exclusively, so portability wise:
- [x] Desktop (Windows & Linux) is probably the only platform we truly care about
  - RT & Mesh Shader usage practically means anything DirectX 12 Ultimate Certified will Just Work(tm)
  - Raster passes a flat per-primitive triangle ID from mesh to fragment shaders for [visibility and material resolve](Source/Renderer/RASTERIZER_LIGHTING_PLAN.md#visibility-buffer-and-material-resolve). Static meshes use a meshlet DAG. Dynamic meshes and curves use implicit groups of up to 32 triangles.
- [-] Android 
  - Inline Ray Tracing is surprisingly solid & widely supported on mobile Androids *nowadays*
  - As ridiculous as it sounds - GPUScene Examples can run on those devices. Turns out you *can* do HW accelerated Path Tracing on mobile...
  - Mesh Shaders are mostly amiss. Newer (8Gen3) Adrenos offer support - not sure about other chips.   
- [-] Metal (iDevices and Macs)  
  - [MoltenVK](https://github.com/KhronosGroup/MoltenVK), [KosmickKrisp](https://docs.mesa3d.org/drivers/kosmickrisp.html)
  - Neither supports RT nor Mesh Shaders.
  - Other examples work on both. That, and Mesa `llvmpipe` (headless)... 
- [x] Lavapipe
  - https://www.vulkan.org/user/pages/09.events/vulkanised-2025/T5-Lucas-Fryzek-Igalia.pdf
  - Get your own build.
    - Windows: https://github.com/pal1000/mesa-dist-win/releases
    - macOS: Try https://github.com/rerun-io/lavapipe-build script to build from source
    - Linux: https://docs.mesa3d.org/install.html      
  - Set `VK_DRIVER_FILES` environ.
    - Powershell: ` $env:VK_DRIVER_FILES="C:\Users\komahuang\Downloads\mesa3d-26.1.3-release-msvc\x64\lvp_icd.x86_64.json"` - note the full path, change this to your own.
    - Bash et al: `export VK_DRIVER_FILES="/path/to/lvp_icd.x86_64.json"`
  - Run stuff from the same shell.


Progressive Path Tracer
---
Sorted by priority (high to low), also w/ future blog post series update on:
- [ ] Tracing from surfaces (for baking lightmaps, probe generation, etc)

Done:
- [x] **Correct** SDR&HDR Color Pipeline
  - Linear BT709 Scene Space (D65), converted to D60 via [Bradford CAT](http://www.brucelindbloom.com/index.html?Eqn_ChromAdapt.html) and encoded as [AP1](https://docs.acescentral.com/encodings/aces2065-1/#transfer-function)
  - Transform then encodes as [ACEScct](https://docs.acescentral.com/encodings/acescct/#encoding-function)
  - Rest of the transform handled by LUTs in ACEScct log space, incl. to display EOTF. See `Scripts/OCIOBakeLUTs.py`
  - Blender OCIO Config used to generated LUTs for SDR/HDR ACES1.3/2.0/AgX/Standard (sRGB. v. PQ) transforms
    - See also https://docs.blender.org/manual/en/latest/render/color_management/
    - Obtains 1-to-1 matching output :)
- [x] Uniform samples per pixel for progressive path tracing
  - [PT mip streaming](ASSET_STREAMING_PLAN.md#path-traced-material-mips) keeps accumulated samples through texture updates. For a fixed-mip reference, turn off **PT mip streaming** under **Textures**.
- [x] Hair Shading
  - [A Practical and Controllable Hair and Fur Model for Production Path Tracing [Chiang et al. 2016]](https://sci-hub.sg/storage/2024/5766/a1c3a0a1d0aeccafa669d9c39f33341d/chiang2016.pdf)
  - Impl based again based on PBRT's https://www.pbr-book.org/4ed/Reflection_Models/Scattering_from_Hair
- [x] Curve (hair, fur) rendering
  - https://github.com/mos9527/Foundation/pull/15
  - Blender `POLY` splines as standard glTF `LINES` + `_RADIUS` + `TEXCOORD_0` (via https://github.com/mos9527/Foundation-Blender-IO)
  - Import bakes Disjoint Orthogonal Triangle Strips (DOTS)    
    - See also [Path-Traced Hair Rendering in Indiana Jones and the Great Circle](https://vulkan.org/user/pages/09.events/vulkanised-2026/1145-Jiho-Choi-NVIDIA%201.pdf)
    - https://github.com/NVIDIA-RTX/RTXCR is used as a reference implementation
- [x] Path Traced Skin BSSRDF
  - Disney BSSRDF from [PBRTv3](https://github.com/mmp/pbrt-v3/blob/master/src/materials/disney.cpp)
  - Uniformly selects exitance point on scattered path via AnyHit + reservoir sampling
- [x] Transparent shadows from Area Lights
  - Environment lights and emissive objects naturally cast caustics.
  - Area lights are also added as procedural geometry into TLAS, allowing them to be hit by BSDF rays and evaluated with MIS w/ NEE.
  - Needs a large energy/firefly clamp.
  - Not done for analytical lights (Point/Directional) as they are delta distributions and cannot be hit by BSDF rays.
    - Conversion to small disk lights is feasible, or another O(N) loop to evaluate all of those inline w/o going through scene BVH
    - Not worth it nonetheless. This is merely brute-forcing.
- [Revisiting Physically Based Shading at Imageworks - Kulla & Conty 2017](https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides_v2.pdf)
  - [x] *Complete* Multiscatter Energy Compensation
    - See also `Scripts/LUTPrecomputeGGX.ipynb`
    - [x] Dielectrics Reflection
      - Approximate aniso materials with the same LUT
    - [x] Dielectrics Transmission
      - Implies another dimension on IOR
      - Darkening *still* noticeable at medium roughness.
        - Cycles suffer from the same issue. Try out https://github.com/mos9527/Foundation-Resources/tree/master/white-furnace
        - The slides, curiously, does not demonstrate white furnace for glass compensation
        - More bounces can somewhat remedy the issue
        - TODO Implement Heitz Random Walk ab initio?
          - https://mos9527.com/posts/foundation/pt-6-path-tracing-adventures/#random-walk-heitz-2016 
- [x] Texture sampling rate via ray differentials for primary rays
  - Easy for camera rays, not so much for ones bouncing off BSDFs 
- [x] Coat BSDF
- [x] Sheen BSDF/SGGX approx.
  - LTC Sheen "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines" https://github.com/tizian/ltc-sheen
  - ~~https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_sheen.pdf~~
- [x] PCG (Independent), Sobol Samplers
- [x] Importance sampling Infinite Image Lights
- [x] Light BVH sampling for scene lights
  - https://github.com/mos9527/Foundation/pull/14
  - https://fileadmin.cs.lth.se/graphics/research/papers/2019/dyn_manylight/MPC19_presentation.pdf, implementation referencing https://github.com/NVIDIAGameWorks/Falcor
  - Also PBRTv4's implementation in https://www.pbr-book.org/4ed/Light_Sources/Light_Sampling
- [x] Emissive triangles in NEE
  - https://github.com/mos9527/Foundation/pull/17

Raster
---
Unfortunately not the favourite child. Maybe one day.
- [x] IBL
- [x] Screen Space Ambient Occlusion
  - [x] [GTAO](https://www.activision.com/cdn/research/PracticalRealtimeStrategiesTRfinal.pdf)
    - GTAO uses current-frame normals and linear Hi-Z. Temporal accumulation checks depth and normals on the half-resolution grid. Lighting upsamples visibility with a bilinear filter, which can soften occlusion at silhouettes. The occlusion culler retains its separate history.
- [x] Screen reflections and screen diffuse GI default on. RT shadows also default on when inline ray queries are available. Each effect has its own toggle.
  - **RT Shadow Resolution** sets the per-axis scale of ray-traced direct lighting. **RTGI Resolution** controls screen reflections and screen diffuse GI. Both range from 1% to 100%.
  - In **Raster lighting → Lighting Quality**, **Basic** uses bilinear reconstruction and disables GTAO, RT shadows, SSR and SSGI. **Low** adds hard **Sun Only** shadows at 100% of render resolution. GTAO, RELAX, FSR, SSR and SSGI stay off.
  - **Balanced** and higher presets restore **All lights**, GTAO, RELAX and FSR (when available) and the scene's light sizes. Balanced runs shadows and SSR at 50% per axis. **High** and **Extreme** share the same settings and add 50% SSGI. **Ultra** runs all three effects at 100% and uses tiled light sampling.
  - **Shadow preset → Sun Only (first directional)** (`ViewFlagsBits::RasterSunOnlyShadows`) traces at most one shadow ray per shadow texel. Only the first visible directional light in scene order can cast shadows. If it has **Cast shadows** off or there is no directional light, no other light takes its place. Other lights contribute unshadowed center samples on surfaces and in fog. This skips raster Light BVH refitting, light selection and NEE-AT feedback. Switch to **All lights** to use the saved direct sampling settings.
  - **Force hard shadows** (`ViewFlagsBits::ForceRasterHardShadows`) traces toward light centers or the central direction of a distant light. Disk and rectangular lights use their projected area to approximate intensity. Each light's shadow toggle still applies. The override affects raster surfaces and fog without editing the scene.
  - RELAX runs once at the higher active resolution. When the grids differ, the resolve reconstructs the lower-resolution signal using instance IDs, depth and normals. Thin surfaces can lose lighting at low scales. The G-buffer and final composition stay at render resolution.
  - **Direct light sampling** gives all directional and local lights a shared budget of 1, 2 (default) or 4 visibility samples per opaque shadow texel per frame. At 50% resolution per axis this averages up to 0.25, 0.5 or 1 sample per render pixel. Both Light BVH and Uniform exclude the sky and emissive clusters. Environment lighting continues through IBL. With one sun and no local emitters, the shader skips light selection and traces at most one ray for hard shadows. A soft sun can use the full budget for angular samples.
  - **Light sequence** selects spatiotemporal blue noise (STBN, default) or PCG for stratified light selection and emitter sampling. With NEE-AT, **NEE candidates** controls the number of proposals per visibility sample. At 2 spp with four candidates, the shader evaluates up to eight proposals and traces at most two shadow rays per texel. Multiple bright suns can introduce significant noise at low spp, even with hard shadows.
  - **Tiled reference** evaluates punctual lights and samples one finite emitter per texel. The graphics queue can trace SSR/SSGI concurrently. Composition applies GTAO to diffuse environment light.
  - [ ] Experiment with ReSTIR DI using the finite-light BVH selection probability for the initial candidates. Compare moving lights and newly visible surfaces against the tiled reference.
  - SSR and SSGI walk the current frame’s linear Hi-Z on the graphics queue. Each ray records a visible hit pixel. A separate resolve samples that pixel’s current lighting after RT direct is ready. Screen misses use the local probe or sky for diffuse and the environment for glossy.
  - RELAX filters the combined diffuse and specular signals once. With RELAX off, composition reconstructs the raw signals.
  - **Raster lighting → Lighting upsampling** controls the final step from the combined lighting grid to render resolution. **Low** selects **Bilinear**, which uses hardware filtering and can blend light across silhouettes. **Balanced** and higher select **Bilateral** to preserve edges using instance IDs, depth and normals. The filter has no effect at full lighting resolution, on raw RT views or on viewport reconstruction.
  - With RT shadows alone, **Lighting** can overlap the RT direct and linear Hi-Z passes. **Pack raster direct lighting** demodulates the samples. **Raster screen lighting compose** upsamples them, restores the material response and adds them to the base lighting.
  - **RT direct lighting** shows the raw shaded trace before filtering. **RT shadow visibility** shows the fraction of shadow rays that reach their lights. White means clear or no ray required. Blocked samples and the sky are black.
  - **Visibility Buffer** is available in Raster under **Viewport → Display** and in the viewport debug toolbar. Choose **Triangle ID**, **Instance ID**, **Barycentrics**, **Facing** or **Reactive Mask**. RGB represents the three corner weights. Teal faces the camera and orange faces away. The default queue includes opaque and masked geometry. Use **Debug queues** to inspect other layers as depth-tested surfaces. Turn off **sRGB for debug views** to see raw values.
  - **Motion vectors** in Raster and Realtime PT visualize previous minus current screen position. Hue shows direction and brightness shows speed in render pixels per frame. Stationary pixels are black.
- [ ] _Really_ Speed up meshlet continuous LOD selection.
  - We're O(N). Nanite does it O (log N) via BVH
- [ ] Light Probe Volumes Baking
  - Some kind of probe volume, generated by our PT.
- [ ] Lightmap Baking
  - Same as above.  
- [ ] Surface Cache RTGI
  - Realtime PT, but only for diffuse contribution.

Realtime Path Tracer
---
- [ ] ReSTIR DI
- [ ] Basic temporal denoiser
- [ ] Integrate vendor-specific denoisers (NVIDIA DLSS-G, AMD FSR-RR)
