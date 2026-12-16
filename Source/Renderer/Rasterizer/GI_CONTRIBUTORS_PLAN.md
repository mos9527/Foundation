# Baked GI contributors

**Proposal for APV and Lightmap.** Let an artist take the Lightwell hand light and sliding roof out of a bake without hiding either from the scene. Moving, editing or deleting an excluded object should leave a running bake, the published result and the next fixed-seed bake unchanged.

## Authoring contract

Add **Contribute to baked GI** to each mesh instance and each analytic light. Store the override on the component, so two instances of one asset can differ. Missing values default to enabled under the existing visibility and eligibility rules. Preserve APV's exclusion of skins, curves and animated hierarchies. Check LM eligibility only after filtering, so an excluded skinned character can stay visible while baking.

| Component | Enabled | Disabled |
| --- | --- | --- |
| Analytic light | Include eligible direct and indirect paths for the chosen bake policy. | Omit it from baking. Keep realtime light and shadow settings. |
| Mesh instance | Include occlusion, emission and diffuse bounce. Eligible LM receivers get charts. | Omit geometry, shadows, emission, bounce and LM charts. Keep normal rendering and picking. |

GI reception is a separate decision. In v1, dynamic meshes may sample APV as usual. LM assigns charts to eligible static contributors by default. Keep a distinct receiver list so contributor-only occluders can be supported without charts, as in the authored UV1 path. Defer explicit receiver-only LM meshes. Their transforms and UVs affect baked output even when they contribute no light.

The toolbar selects one preview at a time. Unlit is a flattened view of the same lightmap. Keep the LM and Unlit previews explicit about showing only baked lighting. Draw excluded geometry separately for context and picking, with a clear fallback material. A live direct-light overlay would be separate work. Never add baked direct light twice. Preserve the environment and the existing APV transfer and sun policies.

## Implementation order

1. **Define membership and invalidation together.** Add flags to [SceneMeshInstance](../../../Editor/Scene.hpp) and [SceneLight](../../../Asset/Scene.hpp), Inspector controls, undo, document round trips, asset replacement and cook support. Build one filtered description of geometry, emitters, lights, reachable materials and textures, plus the LM receiver list. Use stable component IDs and deterministic ordering. Map those IDs to dense bake indices and current viewport IDs separately. Keep the live scene intact.
2. **Start with local lights.** Build a bake-specific light list and sampling distribution from included lights. Keep the sky slot and remap any transfer sun. Use the same list for direct lighting, bounces, light BVH construction, selection probabilities and MIS. First prove the Hand light test below. Ship the toggle only when filtering and invalidation both work.
3. **Apply the same contract to mesh instances.** Reference immutable geometry and texture resources from a filtered bake scene. Build the bake TLAS, emissive clusters and sampling distributions from included instances. Apply the selection to ray hits, shadows, APV placement, visibility, refinement and surface cache training. Build LM charts and coverage from receivers only. Filtering a sampled emitter after selection in [IBakeLighting.h](../Shaders/IBakeLighting.h) leaves a null event and can change noise at fixed sample count.
4. **Publish and reload by identity.** Derive the running job key, stale checks and serialized fingerprints from the same selected inputs. Replace whole-scene dependencies in [GPUScene::GetBakeSourceKey](../GPUScene/Probes.cpp), [ProbeSourceHash](../../../Editor/Scene.cpp), [LightmapStamp](../../../Editor/Lightmapper.cpp) and [LightmapSourceHash](../../../Asset/Lightmap.cpp). Track bake settings and receiver layout separately. Hash effective world transforms and referenced material and image content. Ignore transient GPU handles, excluded data and unrelated array indices. Rebind IDs on preview and reload. Version the binding format if serialized IDs change and test legacy data.

A membership change invalidates the affected result once. Subsequent edits to excluded inputs leave it valid. Moving an excluded parent that carries an included child still changes that child's world transform. A shared material edit still counts if an included mesh uses it. Preserve retirement fences and resource ownership separately from the content key so unrelated edits cannot free inputs to a running job.

## Lightwell acceptance tests

- Exclude **Hand light**, bake, then move, recolor, hide, delete and reinsert it during and after a bake. Realtime lighting responds. No stale warning or cancellation occurs. A repeat on the same GPU with fixed settings and seed has identical baked coefficients.
- Exclude **Sliding roof** and an emissive mesh. Compare with the same scene with both removed. Check skylight, shadows, emissive sampling, APV cells, LM UVs, coverage and coefficients. An excluded mesh inserted before a receiver must preserve picking and binding.
- Re-enable one component. Invalidate once. Changing an included light, shared material or parent transform invalidates again. Check undo, redo, reopen and cook. Verify old documents retain their previous defaults.
- Check empty receiver sets, sky-only lighting and multiple instances sharing a mesh. Camera navigation and selection never invalidate either bake.
