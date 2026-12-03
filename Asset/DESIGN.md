# Shared asset loading and cooking

`Asset::FImportedScene` owns CPU scene data. Nodes, materials, textures and geometry refer to one another by scene-local indices. Two glTF nodes can reference one imported mesh. A volume carries its bounds, optical properties and density texture index. The scene can outlive the parser and can be used without creating a graphics device.

| Target | Responsibility |
| --- | --- |
| `Foundation_Asset` | Imported scene records, transforms and material texture references. |
| `Foundation_AssetImporter` | glTF and GLB import, including EXT and KHR meshopt buffer views, CPU mesh and curve preparation, and image decoding and encoding. |
| `Foundation_VolumeDensityBake` | Optional NanoVDB grid discovery and baking. Its sources sit alongside glTF in `Asset/Importer/`. NanoVDB, zlib and exception settings are private dependencies. |
| `Foundation_ResourceData` | Low-level mesh, curve, texture and blob layouts shared by tools and GPUScene. |
| Editor and renderer examples | Choose the resources to upload, retain inputs, map asset indices to GPU handles, and submit scene tables. |

Renderer can be built with `FOUNDATION_WITH_ASSET=OFF`. The glTF viewer can be built with `FOUNDATION_WITH_EDITOR=OFF` and `FOUNDATION_WITH_VOLUME_IMPORTER=OFF`.

## Source consumers

A viewer or offline tool can read glTF with the same call. A failed import leaves the output untouched.

```cpp
#include <Asset/Importer/Gltf.hpp>

Asset::FImportedScene scene;
String error;
if (!Asset::ImportGltf(path, scene, error))
    return false;
```

The NanoVDB importer returns the same scene type. Editor also requests the available grid names and the selected grid for rebaking.

```cpp
#include <Asset/Importer/VolumeDensityBake.hpp>

Asset::VolumeGridSelection grids;
if (!Asset::ImportNanoVDB(path, {.grid = "density", .maxResolution = 256}, scene, error, &grids))
    return false;
auto const& volume = scene.volumes.front();
auto const& density = scene.textures[volume.densityTexture].image;
```

The glTF viewer in [Examples/Renderer/Gltf.cpp](../Examples/Renderer/Gltf.cpp) renders rigid instances in their rest pose. Its upload loop uses the per-resource GPUScene API. A texture submission borrows the image bytes.

```cpp
FBlobDeserializer blobs(image.bytes);
auto result = gpu.Upload(&blobs, textureDescriptor, handle);
```

`InProgress` means a handle was allocated and queued. GPUScene copies the blob reader, which borrows its bytes, and retains a pointer to the descriptor. Keep both the bytes and descriptor at stable addresses until completion. Drive the queue with `Poll(0)` and check each resource with `Query(handle)` before publishing instances. The `FTexture` and `FImportedMesh` convenience overloads call `Join()` internally.

## Editor loading

`Workspace::Open` copies the path and queues the request. For a scene replacement, Editor drains outstanding uploads and waits across frames for the last graphics, compute and transfer submissions. It destroys the outgoing viewport graphs and GPUScene before the import worker opens the new file. This releases geometry pages, acceleration structures and textures before incoming resources need GPU memory. A failure or cancellation after unload leaves an empty Untitled document.

A dedicated import worker reads each file and coordinates preparation. It shares glTF texture decoding, environment filtering and per-mesh packing with an import-only job pool. Textures retain their first-use order and packed geometry retains scene order. NanoVDB density baking runs on the coordinator. `Workspace::AdvanceLoads` submits bounded GPU batches and polls each frame, including while minimized. The loading window shows the file, stage, ready resource count, Cancel and a scrollable view of the Editor console starting when the request was queued. Texture and geometry messages identify the resource during preparation, submission and completion.

Append remaps new records into the live document while its existing resources remain available. Rebake publishes a fresh texture and its bounds and density maximum together. Errors and cancelled requests retain their inputs until submitted work drains. Superseded or deleted rebake targets cannot receive stale output. Old handles retire against graphics, compute and transfer queue checkpoints.

Editor reuses viewport graphs on additive changes when their resource requirements match. First-use pipeline setup and viewport resize can still take frame time.

## Cooked content later

A future `FSerializedScene` can represent the same scene-local relationships over mapped blob ranges. Start with `FSerializedMesh`, `FSerializedCurve`, `FSerializedTexture` and `FBlobRef`. Define a versioned manifest with fixed field widths, byte order, range and reference validation. A cooked viewer would retain the package mapping until its uploads complete. The acceptance check is to cook a scene, remove its source files and render it with the importer targets disabled.
