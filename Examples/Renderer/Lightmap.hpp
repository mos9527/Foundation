#pragma once
#include <Asset/Lightmap.hpp>
#include <argh.h>
#include "Examples.hpp"

void SetLightmapLights(Asset::FImportedScene const& scene, Span<GSLight> lights);
bool BakeGltfLightmap(Asset::FImportedScene& scene, GPUScene& gpu, ExampleVulkanContext& ctx,
                      argh::parser const& args, String& error);
bool ExportGltfLightmap(Asset::FImportedScene& scene, const char* path, argh::parser const& args, String& error);
