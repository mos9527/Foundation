#include "VolumeDensityBake.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <limits>
#include <nanovdb/io/IO.h>
#include <nanovdb/math/SampleFromVoxels.h>
#include <vector>

namespace fs = std::filesystem;
namespace
{
    std::ifstream OpenGrid(fs::path const& path)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
            throw std::runtime_error("Could not open the NanoVDB file");
        // GridHandle probes a raw header before trying container I/O. Abort a short
        // read before it can use a partially initialized header or keep seeking.
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        return stream;
    }

    auto ReadDensity(fs::path const& path, char const* name)
    {
        auto stream = OpenGrid(path);
        auto handle = name ? nanovdb::io::readGrid(stream, std::string(name), nanovdb::HostBuffer{})
                           : nanovdb::io::readGrid(stream, 0, nanovdb::HostBuffer{});
        auto const* grid = handle.grid<float>();
        if (!grid || grid->isLevelSet() || grid->tree().root().background() != 0)
            throw std::runtime_error("Expected a float density grid with zero background in " + path.string());
        return handle;
    }

    void Bake(fs::path const& input, char const* name, uint32_t maxResolution, DensityBakeSink const& sink, std::atomic_bool const* cancel)
    {
        std::vector<fs::path> files;
        bool sequence = fs::is_directory(input);
        if (sequence)
        {
            for (auto const& entry : fs::directory_iterator(input))
                if (entry.is_regular_file() && entry.path().extension() == ".nvdb")
                    files.push_back(entry.path());
            std::sort(files.begin(), files.end());
        }
        else
            files.push_back(input);
        if (files.empty())
            throw std::runtime_error("No .nvdb files in input directory");

        // Use a common world-space lattice even if active voxels or the grid transform move.
        nanovdb::Vec3d lo(std::numeric_limits<double>::infinity()), hi(-lo[0]);
        double spacing = lo[0];
        nanovdb::GridHandle<> single;
        for (auto const& path : files)
        {
            if (cancel && cancel->load()) throw std::runtime_error("Bake cancelled");
            auto handle = ReadDensity(path, name);
            auto const& grid = *handle.grid<float>();
            if (grid.isEmpty())
                continue;
            auto const& box = grid.indexBBox();
            for (int mask = 0; mask < 8; ++mask)
            {
                nanovdb::Vec3d corner;
                for (int axis = 0; axis < 3; ++axis)
                    corner[axis] = mask & (1 << axis) ? box.max()[axis] + 0.5 : box.min()[axis] - 0.5;
                auto p = grid.indexToWorld(corner);
                for (int axis = 0; axis < 3; ++axis)
                {
                    lo[axis] = std::min(lo[axis], p[axis]);
                    hi[axis] = std::max(hi[axis], p[axis]);
                }
            }
            auto size = grid.voxelSize();
            spacing = std::min({spacing, size[0], size[1], size[2]});
            if (files.size() == 1)
                single = std::move(handle);
        }
        if (!std::isfinite(spacing) || spacing <= 0)
            throw std::runtime_error("The sequence has no finite nonempty density domain");
        if (maxResolution)
            for (int axis = 0; axis < 3; ++axis)
                spacing = std::max(spacing, (hi[axis] - lo[axis]) / maxResolution);
        uint32_t extent[3]{};
        size_t bytes = sizeof(float);
        for (int axis = 0; axis < 3; ++axis)
        {
            double n = std::ceil((hi[axis] - lo[axis]) / spacing);
            if (maxResolution)
                n = std::min(n, double(maxResolution));
            if (!(n >= 1 && n <= UINT32_MAX / bytes))
                throw std::runtime_error("Baked density exceeds the renderer texture upload size");
            extent[axis] = uint32_t(n);
            bytes *= extent[axis];
            hi[axis] = lo[axis] + spacing * extent[axis];
        }
        std::printf("GSVolume world bounds [%.9g %.9g %.9g] [%.9g %.9g %.9g], %u x %u x %u\n", lo[0], lo[1], lo[2],
                    hi[0], hi[1], hi[2], extent[0], extent[1], extent[2]);

        std::fflush(stdout);
        for (auto const& path : files)
        {
            auto handle = files.size() == 1 ? std::move(single) : ReadDensity(path, name);
            auto const& grid = *handle.grid<float>();
            auto accessor = grid.getAccessor();
            auto sampler = nanovdb::math::createSampler<1>(accessor);
            FTexture texture(GLOBAL_ALLOC);
            texture.Initialize(RHIResourceFormat::R32SignedFloat, RHITextureDimension::E3D, extent[0], extent[1],
                               extent[2]);
            texture.bytes.resize(bytes);
            float maximum = 0;
            size_t offset = 0;
            for (uint32_t z = 0; z < extent[2]; ++z)
            {
                if (cancel && cancel->load()) throw std::runtime_error("Bake cancelled");
                for (uint32_t y = 0; y < extent[1]; ++y)
                    for (uint32_t x = 0; x < extent[0]; ++x)
                    {
                        auto world = lo + nanovdb::Vec3d(x + 0.5, y + 0.5, z + 0.5) * spacing;
                        float density = sampler(grid.worldToIndex(world));
                        if (!(density >= 0 && std::isfinite(density)))
                            throw std::runtime_error("Invalid density in " + path.string());
                        maximum = std::max(maximum, density);
                        std::memcpy(texture.bytes.data() + offset, &density, sizeof(density));
                        offset += sizeof(density);
                    }
            }
            sink(path, std::move(texture), maximum, float3(lo[0], lo[1], lo[2]), float3(hi[0], hi[1], hi[2]));
        }
    }
} // namespace

bool ListVolumeDensityGrids(fs::path const& input, std::vector<std::string>& grids, std::string& error)
{
    try
    {
        auto stream = OpenGrid(input);
        grids.clear();
        nanovdb::io::FileHeader header;
        stream.read(reinterpret_cast<char*>(&header), sizeof(header));
        stream.seekg(0);
        auto record = [&](auto const& info)
        {
            if (info.gridType == nanovdb::GridType::Float && info.gridClass != nanovdb::GridClass::LevelSet)
                grids.push_back(info.gridName);
        };
        if (header.isValid() && header.version.isCompatible())
        {
            // Stop at the actual end of the file so an unexpected EOF inside a
            // segment is an import error, even in the middle of a grid payload.
            auto end = static_cast<std::streamoff>(fs::file_size(input));
            nanovdb::io::Segment segment;
            while (stream.tellg() < end)
            {
                segment.read(stream);
                for (auto const& info : segment.meta)
                {
                    if (info.fileSize > uint64_t(end - static_cast<std::streamoff>(stream.tellg())))
                        throw std::runtime_error("Truncated NanoVDB grid payload");
                    record(info);
                    stream.seekg(static_cast<std::streamoff>(info.fileSize), std::ios::cur);
                }
            }
        }
        else
        {
            for (auto const& info : nanovdb::io::readGridMetaData(stream))
                record(info);
        }
        if (grids.empty())
            throw std::runtime_error("No float density grids in this NanoVDB file");
        return true;
    }
    catch (std::exception const& e)
    {
        error = e.what();
        return false;
    }
}

bool BakeVolumeDensity(fs::path const& input, char const* grid, uint32_t maxResolution, DensityBakeSink const& sink,
                       std::string& error, std::atomic_bool const* cancel)
{
    try
    {
        Bake(input, grid, maxResolution, sink, cancel);
        return true;
    }
    catch (std::exception const& e)
    {
        error = e.what();
        return false;
    }
}

bool Asset::ImportNanoVDB(char const* path, VolumeImportOptions const& options, FImportedScene& out,
                          String& error, VolumeGridSelection* selection, std::atomic_bool const* cancel)
{
    const auto file = std::filesystem::u8path(path);
    std::vector<std::string> names;
    std::string message;
    if (!ListVolumeDensityGrids(file, names, message))
    {
        error = Format("Could not import {}. {}", path, message.c_str());
        return false;
    }
    String grid = options.grid;
    if (grid.empty())
        grid = std::find(names.begin(), names.end(), "density") != names.end() ? "density" : names.front().c_str();
    FImportedScene incoming;
    if (!BakeVolumeDensity(file, grid.c_str(), options.maxResolution,
        [&](auto const& source, FTexture&& texture, float maximum, float3 lo, float3 hi)
        {
            auto node = int(incoming.nodes.size());
            auto& volume = incoming.volumes.emplace_back();
            volume.node = node;
            volume.densityTexture = uint32_t(incoming.textures.size());
            volume.boundsMin = lo;
            volume.boundsMax = hi;
            volume.maxDensity = maximum;
            incoming.textures.push_back({ConstructShared<FTexture>(GLOBAL_ALLOC, std::move(texture))});
            incoming.order.push_back(node);
            auto stem = source.stem().u8string();
            incoming.nodes.push_back({.name = String(reinterpret_cast<char const*>(stem.data()), stem.size()),
                                      .origin = (lo + hi) * .5f});
        }, message, cancel))
    {
        error = Format("Could not bake {}. {}", path, message.c_str());
        return false;
    }
    if (selection)
    {
        selection->grids.clear();
        for (auto const& name : names)
            selection->grids.emplace_back(name.c_str());
        selection->selected = std::move(grid);
    }
    out = std::move(incoming);
    return true;
}
