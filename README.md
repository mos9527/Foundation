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

Open **Render → Post-processing** to adjust bloom, motion blur, vignette, and color grading on any renderer. **Motion blur** defaults to a shutter speed of 1/25 s and a maximum of 16 samples. A faster shutter shortens the trail. A higher sample cap smooths long trails. **Color grading** applies white balance and the RGB channel mixer before contrast, saturation, and the view LUT. The mixer tabs select the output channel, and the three sliders set the contribution from each input.

Under **Automatic camera**, **Auto exposure** meters the view against 18% gray. **Adaptation time** sets how long it takes to close half the exposure difference. Zero adapts immediately. **Compensation (EV)** shifts the result by the chosen number of stops. The **Luminance histogram** shows the scene before exposure, with zero EV at 18% gray.

**Autofocus** enables depth of field and initially tracks the center of the viewport. Drag the focus ring onto a subject, then adjust **Focus bias** in meters. Negative values bring focus closer and positive values move it beyond the subject. The ring stays visible while autofocus is active. Its guide lines blink once per second while the pointer is over the viewport. Turning autofocus off restores the authored focus distance.

**Depth of field** edits the same physical lens as the Camera tab. **Color management** sets the view transform and provides the same exposure compensation in manual mode. **Bypass effects** compares the frame using manual exposure and the selected view LUT. Grading edits work on a paused progressive trace. Enabling a spatial effect or reloading its shaders rebuilds the view graph.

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
