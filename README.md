# Foundation

[![Docs](https://img.shields.io/badge/foundation-docs-orange)](https://mos9527.com/Foundation)
[![Build](https://github.com/mos9527/Foundation/actions/workflows/build.yml/badge.svg)](https://github.com/mos9527/Foundation/actions/workflows/build.yml)
[![Nightly Builds](https://img.shields.io/badge/example-builds-cyan)](https://nightly.link/mos9527/Foundation/workflows/build/dev)

<img src="https://raw.githubusercontent.com/mos9527/Foundation/refs/heads/dev/Images/watercolor-v1-4096spp.png" alt="WaterColor v1.0" style="width:100%;max-width:100%;display:block;">

*Image: [WaterColor V1 scene](https://github.com/mos9527/Foundation-Resources/tree/master/watercolor) rendered with the Progressive Path Tracer `PT`, 4096 spp, Fast preset*

Please check out the [Documentation](https://mos9527.com/Foundation/) for more info. 

## Blog Posts 
- https://mos9527.com/posts/foundation/pt-1-mesh-shader-continous-lod/
- https://mos9527.com/posts/foundation/pt-2-gpu-driven-pipeline-with-culling/
- https://mos9527.com/posts/foundation/pt-3-profiler-and-wave-intrinsics/
- https://mos9527.com/posts/foundation/pt-4-mesh-quantization/
- https://mos9527.com/posts/foundation/pt-5-texture-compression-and-gbuffer/
- https://mos9527.com/posts/foundation/pt-6-path-tracing-adventures/

## Labs

### Post-processing

Open **Render → Post-processing** in the editor to try bloom, motion blur, vignette, saturation, and contrast on any renderer. **Bypass effects** compares the same frame with the camera exposure and view LUT applied. Numeric edits work on a paused progressive trace. Enabling a spatial effect or reloading its shaders rebuilds the view graph.

Under **Automatic camera**, **Auto exposure** meters the view against 18% gray. **Autofocus** enables depth of field and initially tracks the center of the viewport. Drag the focus ring onto a subject to track depth at its screen position. The ring stays visible while autofocus is active. Its guide lines blink once per second while the pointer is over the viewport. Each automatic control makes its manual setting read-only while active. Turning it off restores the authored setting. The optional **Luminance histogram** shows the scene before exposure, with zero EV at 18% gray.

**Depth of field** edits the same physical lens as the Camera tab. **Color management** is the final section in the stack, with the view transform and exposure offset for this viewport.

For a pixel-local experiment, add a parameter to [PostprocessSettings.h](Source/Renderer/Shaders/PostprocessSettings.h) and evaluate it in [UberPostprocess](Source/Renderer/Shaders/IPostprocess.slang). Build the `Shader_EditorDisplay` target, then use **Reload compiled shaders** in the editor. Changes to the settings layout also require rebuilding and restarting the editor.

For a neighborhood or temporal effect, register a [post-process feature](Source/Renderer/Postprocess.hpp) after building the renderer. Features can request motion vectors with `ctx.MotionVectors()` or a composed HDR input with `ctx.SceneColor()`. The graph creates these on first use. The editor's graph inspector exposes the intermediate textures and pass timings.

~~~cpp
auto filtered = outputs;
Postprocess::FeatureContext stack{renderer, resources, filtered};
Postprocess::Feature effects[] = {Postprocess::MotionBlurFeature(&blur), Postprocess::BloomFeature(&bloom)};
Postprocess::BuildStack(stack, effects);
~~~

The effect configs live with the view. Its display shader combines the filtered AOVs (or a feature's replacement `stack.color`) and optional `stack.bloom`, then runs the pixel-local adjustments and view transform.

### Denoisers, Reconstruction and Spatio-Temporal Reuse
#### Denoising 
- Basic temporal accumulation super-sampling [Rasterizer]
- Diffuse and specular denoising in Realtime Pathtracer with [NVIDIA NRD RELAX](https://github.com/NVIDIA-RTX/NRD)
##### Links
- [VARIABLE RATE RAY TRACING IN CALL OF DUTY: MODERN WARFARE 4](https://advances.realtimerendering.com/s2026/index.html#:~:text=Rate%20Ray%20Tracing%20(-,VRRT,-)%20system%20designed%20to)
#### Sampling
- TODO ReSTIR
