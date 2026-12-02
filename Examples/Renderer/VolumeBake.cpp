#include <Asset/Importer/VolumeDensityBake.hpp>
#include <cstdio>
#include <fstream>
namespace fs = std::filesystem;

namespace
{
    struct DDSWriter : FWriter
    {
        std::ofstream file;
        explicit DDSWriter(fs::path const& path) : file(path, std::ios::binary)
        {
            file.exceptions(std::ios::badbit | std::ios::failbit);
        }
        size_t write(void const* data, size_t size) override
        {
            file.write(static_cast<char const*>(data), size);
            return size;
        }
    };

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4)
    {
        std::fprintf(
            stderr,
            "Usage: VolumeBake input.nvdb output.dds [grid-name] or VolumeBake input-dir output-dir [grid-name]\n");
        return 1;
    }
    fs::path input(argv[1]), output(argv[2]);
    bool sequence = fs::is_directory(input);
    if (!sequence && output.extension() != ".dds")
    {
        std::fprintf(stderr, "Specify a .dds output for a single input grid\n");
        return 1;
    }
    std::string error;
    bool baked = BakeVolumeDensity(
        input, argc == 4 ? argv[3] : nullptr, 0,
        [&](fs::path const& path, FTexture&& texture, float, float3, float3)
        {
            if (sequence)
                fs::create_directories(output);
            auto dest = sequence ? output / path.filename().replace_extension(".dds") : output;
            DDSWriter writer(dest);
            FSerialize(writer, texture);
            writer.file.close();
        },
        error);
    if (!baked)
        std::fprintf(stderr, "VolumeBake: %s\n", error.c_str());
    return baked ? 0 : 1;
}
