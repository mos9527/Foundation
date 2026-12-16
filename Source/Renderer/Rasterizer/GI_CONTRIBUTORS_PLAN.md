# Baked GI contributors

**Contribute to baked GI** is enabled by default. It affects APV, reflection probe captures and the Editor lightmapper. Lightmap and Unlit display the same baked field. The ordinary realtime renderer, Play, visibility and shadow controls remain independent.

## Editor controls

- Select a light and open **Object → Light**. Disable **Contribute to baked GI** for movable lights such as the Lightwell hand light.
- Select a mesh object and open **Object → Baked lighting**. The checkbox sets all its mesh instances. Expand **Individual meshes** for separate overrides. A mixed selection displays a dash. Lightwell's sliding roof has three parts.
- The flag belongs to the instance. Other copies of the same asset and users of the same material keep their own settings. Undo, project documents, portable documents and desktop cooking preserve overrides. Older documents retain their previous defaults.

| Component | Enabled | Disabled |
|---|---|---|
| Analytic light | Include eligible direct and indirect paths for the chosen bake policy. | Exclude from sampling, the light BVH and APV sun transfer. |
| Rigid mesh | Include occlusion, emission and diffuse bounce. Eligible LM receivers get charts. | Skip the bake TLAS, shadows, emission, bounce, probe placement and LM charts. |

Reception remains separate. A moving object can sample APV with contribution disabled. APV still excludes skins, curves and animated hierarchies. LM requires rigid triangle contributors. Disable contribution on unsupported geometry before baking. At least one eligible visible mesh is required.

In Lightmap mode the Editor keeps excluded objects visible and selectable, including skins and curves. They receive direct light and sky ambient. On baked receivers, contributing lights keep their live specular response and excluded lights contribute both diffuse and specular. Unlit and Lighting only use base color and emission for objects outside the atlas.

## Implementation

[Scene::Commit](../../../Editor/Scene.cpp) keeps the full realtime scene and a second list of eligible lights in authored order. Both include the environment. [GPUScene](../GPUScene/GPUScene.cpp) builds an immutable view for each Editor bake with dense instance and material tables, a dedicated TLAS, emitter clusters and a new sampling distribution. Geometry buffers, bottom-level acceleration structures and resident textures are borrowed from the live scene. The scene-wide fixed mip budget still applies. Bake jobs release the view after their submission fences retire.

Filtering before BVH construction keeps excluded emitters out of the selection probabilities and MIS weights. [Probe relighting](../GPUScene/Probes.cpp) and freezing a sun transfer use the same selected lights. [The lightmapper](../../../Editor/Lightmapper.cpp) unwraps only contributors and resolves only their materials and images. A per-view table binds mesh-local UV1 and the atlas transform to current viewport instance IDs. Changing the visibility of an excluded mesh rebuilds that table while retaining the atlas.

Changing membership invalidates affected lighting. Later changes to excluded objects leave it valid. Shared material edits and motion of an excluded parent still matter if they change an included mesh. The session key uses effective transforms and immutable asset identities. The persisted probe fingerprint uses authored content and locally assigned resource indices. Older fingerprints remain accepted for scenes without explicit exclusions.

## Regression checks

- [Lightwell](../../../Editor/Tests/Lightwell.cpp) exercises the hand light and sliding roof, edits and removes excluded inputs, verifies undo, redo, project reload and desktop cooking, and runs the playable scene.
- [Document tests](../../../Editor/Tests/Document.cpp) cover shared material dependencies, masked instances, asset renumbering and legacy probe hashes.
- For GPU comparisons, insert a bright local light and an emissive mesh ahead of an existing receiver. Compare a filtered bake with a scene that omits both objects on the same GPU with a fixed seed. Check APV coefficients, lightmap coverage, UVs and texels. Change the excluded inputs while tracing and verify that the active job finishes.
