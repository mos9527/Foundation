#pragma once
#include <Asset/LightmapExport.hpp>
#include <Renderer/Rasterizer/LightmapBake.hpp>

namespace Editor
{
    struct Workspace;

    // The finished data may outlive the document while a worker is writing it.
    // Keep the contributor table and shared cooked receivers, without decoded
    // material textures or the expanded tracing geometry.
    struct LightmapResult
    {
        Asset::FImportedScene snapshot;
        Vector<SharedPtr<const Asset::Mesh>> meshes{GLOBAL_ALLOC};
        FLightmap map;
        LightmapBakeDebug debug;
        Vector<uint32_t> charts{GLOBAL_ALLOC};
        Vector<float4> unlit{GLOBAL_ALLOC};

        bool Expand(Asset::FImportedScene& scene, String& error, std::atomic<bool> const* cancelled = nullptr) const;
    };

    struct AssetLoad;
    void PrepareLoadedLightmap(AssetLoad& load, JobSystem* workers);
    void DrawLightmapInspector(Workspace& w, SharedPtr<const LightmapResult> const& result);
} // namespace Editor
