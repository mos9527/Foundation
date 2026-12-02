#pragma once
#include <Renderer/Texture.hpp>
#include <filesystem>
#include <functional>
#include <string>

// Each frame uses the same world-space domain. Zero maxResolution preserves native voxel spacing.
using DensityBakeSink = std::function<void(std::filesystem::path const&, FTexture&&, float maximum,
                                           Foundation::Math::float3 boundsMin, Foundation::Math::float3 boundsMax)>;
bool BakeVolumeDensity(std::filesystem::path const& input, char const* grid, uint32_t maxResolution,
                       DensityBakeSink const& sink, std::string& error);
