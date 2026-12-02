#pragma once
#include <Renderer/Texture.hpp>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// List scalar float grids suitable for a density bake, in file order.
bool ListVolumeDensityGrids(std::filesystem::path const& input, std::vector<std::string>& grids, std::string& error);

// Each frame uses the same world-space domain. Zero maxResolution preserves native voxel spacing.
using DensityBakeSink = std::function<void(std::filesystem::path const&, FTexture&&, float maximum,
                                           Foundation::Math::float3 boundsMin, Foundation::Math::float3 boundsMax)>;
bool BakeVolumeDensity(std::filesystem::path const& input, char const* grid, uint32_t maxResolution,
                       DensityBakeSink const& sink, std::string& error);
