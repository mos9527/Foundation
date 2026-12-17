#include "LightmapExport.hpp"
#include <Core/UUID.hpp>
#include <filesystem>
#include <fstream>
#include <glm/gtc/packing.hpp>
#include <map>
#include <nlohmann/json.hpp>
#include <stb_image_write.h>
#include <tuple>

namespace
{
    using JSON = nlohmann::json;
    using Bytes = std::vector<uint8_t>;
    namespace fs = std::filesystem;

    void Write(std::ostream& f, const void* data, size_t size) { f.write(static_cast<const char*>(data), size); }

    void Word(std::ostream& f, uint32_t v) { Write(f, &v, sizeof(v)); }

    // Minimal uncompressed scanline OpenEXR. The half planes are stored in
    // channel-name order. Image row zero is glTF v=0 for every output.
    bool WriteEXR(fs::path const& path, Span<const float4> image, uint32_t size, bool alpha)
    {
        std::ofstream f(path, std::ios::binary);
        if (!f)
            return false;
        Word(f, 20000630);
        Word(f, 2);
        auto name = [&](const char* s) { Write(f, s, std::strlen(s) + 1); };
        auto attribute = [&](const char* key, const char* type, uint32_t bytes)
        {
            name(key);
            name(type);
            Word(f, bytes);
        };
        uint32_t channels = alpha ? 4 : 3;
        attribute("channels", "chlist", 18 * channels + 1);
        for (int c = channels - 1; c >= 0; --c)
        {
            f.put("RGBA"[c]);
            f.put(0);
            Word(f, 1); // HALF
            Word(f, 0);
            Word(f, 1);
            Word(f, 1);
        }
        f.put(0);
        attribute("compression", "compression", 1);
        f.put(0);
        for (auto* key : {"dataWindow", "displayWindow"})
        {
            attribute(key, "box2i", 16);
            Word(f, 0);
            Word(f, 0);
            Word(f, size - 1);
            Word(f, size - 1);
        }
        attribute("lineOrder", "lineOrder", 1);
        f.put(0);
        attribute("pixelAspectRatio", "float", 4);
        Word(f, std::bit_cast<uint32_t>(1.f));
        attribute("screenWindowCenter", "v2f", 8);
        Word(f, 0);
        Word(f, 0);
        attribute("screenWindowWidth", "float", 4);
        Word(f, std::bit_cast<uint32_t>(1.f));
        f.put(0);
        uint32_t stride = size * channels * 2;
        uint64_t offset = uint64_t(f.tellp()) + 8 * size;
        for (uint32_t y = 0; y < size; ++y, offset += 8 + stride)
            Write(f, &offset, 8);
        std::vector<uint16_t> row(size * channels);
        for (uint32_t y = 0; y < size; ++y)
        {
            Word(f, y);
            Word(f, stride);
            for (uint32_t x = 0; x < size; ++x)
                for (uint32_t c = 0; c < channels; ++c)
                {
                    float v = image[y * size + x][channels - 1 - c];
                    if (!(std::abs(v) <= 65504.f))
                        return false;
                    row[c * size + x] = glm::packHalf1x16(v);
                }
            Write(f, row.data(), stride);
        }
        f.close();
        return f.good();
    }

    bool EncodePNG(Span<const float4> image, uint32_t size, float ev, Bytes& png)
    {
        Bytes rgba(image.size() * 4);
        float gain = std::exp2(ev);
        for (size_t i = 0; i < image.size(); ++i)
            Asset::LightmapRGBA(image[i], gain, rgba.data() + 4 * i);
        auto append = [](void* user, void* data, int length)
        {
            auto& bytes = *static_cast<Bytes*>(user);
            auto* p = static_cast<uint8_t*>(data);
            bytes.insert(bytes.end(), p, p + length);
        };
        return stbi_write_png_to_func(append, &png, size, size, 4, rgba.data(), 4 * size) != 0;
    }

    bool WritePNG(fs::path const& path, Bytes const& png)
    {
        std::ofstream f(path, std::ios::binary);
        Write(f, png.data(), png.size());
        f.close();
        return f.good();
    }

    // Flatten each binding into final atlas space. For the EXR companion mesh keep material UV0
    // and write final UV1. The standalone unlit version only needs the atlas in TEXCOORD_0.
    // The glTF unlit extension displays the baked base color without applying lighting again.
    // https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_materials_unlit
    bool WriteReceiverScene(fs::path const& path, Asset::FImportedScene const& scene, FLightmap const& map,
                            Bytes const* png = nullptr)
    {
        std::vector<float3> positions, normals;
        std::vector<float2> uv, materialUV;
        std::vector<uint32_t> indices;
        float3 lo(FLT_MAX), hi(-FLT_MAX);
        size_t firstCorner = 0;
        for (auto& b : map.bindings)
        {
            auto& instance = scene.instances[b.instance];
            auto world = scene.nodes[instance.node].world;
            auto& mesh = scene.meshes[b.primitive];
            bool mirrored = determinant(mat3(world)) < 0;
            auto normalMatrix = transpose(inverse(mat3(world)));
            auto append = [&](uint32_t index, float2 coord)
            {
                float3 p(world * float4(mesh.vertices[index].position, 1));
                lo = min(lo, p);
                hi = max(hi, p);
                positions.push_back(p);
                uv.push_back(coord * b.scale + b.offset);
                if (!png)
                {
                    auto n = normalMatrix * mesh.vertices[index].normal;
                    normals.push_back(dot(n, n) > 0 ? normalize(n) : float3(0, 0, 1));
                    materialUV.push_back(mesh.vertices[index].uv);
                }
            };
            const size_t start = indices.size();
            if (map.cornerUV.empty())
            {
                auto base = uint32_t(positions.size());
                for (uint32_t i = 0; i < mesh.vertices.size(); ++i)
                    append(i, mesh.lightmapUV[i]);
                for (auto index : mesh.indices)
                    indices.push_back(base + index);
            }
            else
            {
                // A shared source vertex can straddle a generated UV seam.
                std::map<std::tuple<uint32_t, float, float>, uint32_t> remap;
                for (auto index : mesh.indices)
                {
                    auto coord = map.cornerUV[firstCorner++];
                    auto [it, inserted] =
                        remap.emplace(std::tuple{index, coord.x, coord.y}, uint32_t(positions.size()));
                    if (inserted)
                        append(index, coord);
                    indices.push_back(it->second);
                }
            }
            if (mirrored)
                for (size_t i = start; i < indices.size(); i += 3)
                    std::swap(indices[i + 1], indices[i + 2]);
        }

        JSON doc;
        doc["asset"] = {{"version", "2.0"}, {"generator", "Foundation"}};
        doc["scene"] = 0;
        doc["scenes"] = {{{"nodes", {0}}}};
        doc["nodes"] = {{{"mesh", 0}}};
        auto& primitive = doc["meshes"][0]["primitives"][0];
        primitive["indices"] = 2;
        if (png)
        {
            doc["extensionsUsed"] = {"KHR_materials_unlit"};
            primitive["attributes"] = {{"POSITION", 0}, {"TEXCOORD_0", 1}};
            primitive["material"] = 0;
            auto& material = doc["materials"][0];
            material["extensions"]["KHR_materials_unlit"] = JSON::object();
            material["pbrMetallicRoughness"] = {{"baseColorTexture", {{"index", 0}}}, {"metallicFactor", 0}};
            material["doubleSided"] = true;
            doc["textures"] = {{{"source", 0}, {"sampler", 0}}};
            doc["samplers"] = {{{"wrapS", 33071}, {"wrapT", 33071}, {"minFilter", 9729}, {"magFilter", 9729}}};
            doc["images"] = {{{"bufferView", 3}, {"mimeType", "image/png"}}};
        }
        else
            primitive["attributes"] = {{"POSITION", 0}, {"TEXCOORD_1", 1}, {"TEXCOORD_0", 3}, {"NORMAL", 4}};

        size_t binSize = 0;
        auto view = [&](auto const& data, const char* type, uint32_t component)
        {
            const auto index = doc["bufferViews"].size();
            size_t bytes = data.size() * sizeof(data[0]);
            doc["bufferViews"].push_back({{"buffer", 0}, {"byteLength", bytes}, {"byteOffset", binSize}});
            binSize += bytes;
            if (type)
                doc["accessors"].push_back(
                    {{"bufferView", index}, {"componentType", component}, {"count", data.size()}, {"type", type}});
        };
        view(positions, "VEC3", 5126);
        view(uv, "VEC2", 5126);
        view(indices, "SCALAR", 5125);
        if (png)
            view(*png, nullptr, 0);
        else
        {
            view(materialUV, "VEC2", 5126);
            view(normals, "VEC3", 5126);
        }
        doc["accessors"][0]["min"] = {lo.x, lo.y, lo.z};
        doc["accessors"][0]["max"] = {hi.x, hi.y, hi.z};
        doc["buffers"] = {{{"byteLength", binSize}}};
        auto json = doc.dump();
        while (json.size() % 4)
            json += ' ';
        uint32_t pad = uint32_t((4 - binSize % 4) % 4);
        size_t total = 28 + json.size() + binSize + pad;
        if (total > UINT32_MAX)
            return false;
        std::ofstream f(path, std::ios::binary);
        Word(f, 0x46546c67);
        Word(f, 2);
        Word(f, uint32_t(total));
        Word(f, uint32_t(json.size()));
        Word(f, 0x4e4f534a);
        Write(f, json.data(), json.size());
        Word(f, uint32_t(binSize) + pad);
        Word(f, 0x004e4942);
        Write(f, positions.data(), positions.size() * sizeof(float3));
        Write(f, uv.data(), uv.size() * sizeof(float2));
        Write(f, indices.data(), indices.size() * sizeof(uint32_t));
        if (png)
            Write(f, png->data(), png->size());
        else
        {
            Write(f, materialUV.data(), materialUV.size() * sizeof(float2));
            Write(f, normals.data(), normals.size() * sizeof(float3));
        }
        while (pad--)
            f.put(0);
        f.close();
        return f.good();
    }
} // namespace

void Asset::LightmapRGBA(float4 pixel, float gain, uint8_t* rgba)
{
    for (int c = 0; c < 3; ++c)
    {
        float x = std::max(0.f, pixel[c]) * gain;
        x = x / (1 + x);
        float srgb = x <= .0031308f ? 12.92f * x : 1.055f * std::pow(x, 1.f / 2.4f) - .055f;
        rgba[c] = uint8_t(std::round(255 * srgb));
    }
    rgba[3] = uint8_t(std::round(255 * clamp(pixel.w, 0.f, 1.f)));
}

bool Asset::ExportLightmapFile(const char* path, LightmapFile format, FImportedScene const& scene, FLightmap const& map,
                               uint32_t size, float ev, String& error)
{
    if (format == LightmapFile::Native)
    {
        if (SaveLightmap(path, map))
            return true;
        error = "Cannot write the native lightmap.";
        return false;
    }
    auto target = format == LightmapFile::Irradiance ? LightmapOutput::Irradiance
        : format == LightmapFile::Direction          ? LightmapOutput::Direction
                                                     : LightmapOutput::Unlit;
    Vector<float4> image(GLOBAL_ALLOC);
    if (!ResolveLightmap(scene, map, target, size, image, error))
        return false;

    // Publish a complete file only. A failed encode must leave any previous export intact.
    char uuid[40];
    auto temp = Format("{}.{}.tmp", path, FUUID::Generate().Format(uuid, sizeof(uuid)));
    auto staging = fs::u8path(temp.c_str());
    bool ok;
    if (format == LightmapFile::UnlitGLB || format == LightmapFile::UnlitPNG)
    {
        Bytes png;
        ok = EncodePNG(image, size, ev, png) &&
            (format == LightmapFile::UnlitGLB ? WriteReceiverScene(staging, scene, map, &png) : WritePNG(staging, png));
    }
    else
        ok = WriteEXR(staging, image, size, target != LightmapOutput::Irradiance);
    if (ok && !Foundation::Platform::ReplaceFileGeneration(temp, path))
        return true;
    std::error_code ec;
    fs::remove(staging, ec);
    error = Format("Cannot write {}. Check output permissions and image range.", path);
    return false;
}

bool Asset::ExportLightmapSet(const char* path, FImportedScene const& scene, FLightmap const& map, uint32_t size,
                              float ev, String& error)
{
    if (!MatchesLightmap(scene, map) || !map.Valid())
    {
        error = "Lightmap does not match the source scene, material or UV data.";
        return false;
    }
    auto dir = fs::u8path(path);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        error = Format("Cannot create export directory {}.", path);
        return false;
    }
    JSON info = {{"version", 1},
                 {"size", map.size},
                 {"samples", map.samples},
                 {"bounces", map.bounces},
                 {"lighting", map.indirectOnly ? "indirect" : "fullStaticDiffuse"},
                 {"sourceHash", std::to_string(map.sourceHash)},
                 {"irradiance", "Irradiance.exr"},
                 {"units", "linear E/pi"},
                 {"direction", "Direction.exr"},
                 {"directionSpace", "glTF world"},
                 {"uv", "TEXCOORD_1 * scale + offset, v=0 at first row"}};
    if (map.meshLocal)
    {
        if (!WriteReceiverScene(dir / "Receivers.glb", scene, map))
        {
            error = "Cannot write the receiver mesh with atlas UV1.";
            return false;
        }
        info["version"] = 2;
        info["receivers"] = "Receivers.glb";
        info["uv"] = "TEXCOORD_1 in final atlas space, v=0 at first row";
    }
    if (!map.cornerUV.empty())
    {
        std::ofstream file(dir / "LightmapUV.bin", std::ios::binary);
        Write(file, map.cornerUV.data(), map.cornerUV.size() * sizeof(float2));
        file.close();
        if (!file.good())
        {
            error = "Cannot write generated lightmap coordinates.";
            return false;
        }
        info["uv"] = "Generated per-corner UVs in original triangle index order, v=0 at first row";
        info["cornerUV"] = {{"file", "LightmapUV.bin"}, {"format", "float32x2 little-endian"}};
    }
    size_t firstCorner = 0;
    for (auto& b : map.bindings)
    {
        JSON binding = {{"instance", b.instance},
                        {"primitive", b.primitive},
                        {"node", scene.instances[b.instance].node},
                        {"scale", {b.scale.x, b.scale.y}},
                        {"offset", {b.offset.x, b.offset.y}}};
        if (map.meshLocal)
        {
            binding.erase("scale");
            binding.erase("offset");
            binding["material"] = scene.instances[b.instance].material;
            binding["firstIndex"] = firstCorner;
            binding["indexCount"] = scene.meshes[b.primitive].indices.size();
            firstCorner += scene.meshes[b.primitive].indices.size();
        }
        if (!map.cornerUV.empty())
        {
            size_t count = scene.meshes[b.primitive].indices.size();
            binding["firstCorner"] = firstCorner;
            binding["cornerCount"] = count;
            firstCorner += count;
        }
        info["bindings"].push_back(std::move(binding));
    }
    Vector<float4> image(GLOBAL_ALLOC);
    using Output = Asset::LightmapOutput;
    auto exr = [&](Output target, const char* file, uint32_t resolution)
    {
        if (!Asset::ResolveLightmap(scene, map, target, resolution, image, error))
            return false;
        if (WriteEXR(dir / file, image, resolution, target != Output::Irradiance))
            return true;
        error = Format("Cannot write {}. Check output permissions and FP16 range.", file);
        return false;
    };
    if (!exr(Output::Irradiance, "Irradiance.exr", map.size) || !exr(Output::Direction, "Direction.exr", map.size))
        return false;
    if (!map.indirectOnly)
    {
        if (!exr(Output::Unlit, "Unlit.exr", size))
            return false;
        Bytes png;
        if (!EncodePNG(image, size, ev, png) || !WritePNG(dir / "Unlit.png", png) ||
            !WriteReceiverScene(dir / "Unlit.glb", scene, map, &png))
        {
            error = "Cannot write Unlit PNG or GLB.";
            return false;
        }
        info["unlit"] = {{"hdr", "Unlit.exr"}, {"sdr", "Unlit.png"}, {"scene", "Unlit.glb"},
                         {"size", size},       {"exposureEV", ev},   {"toneMap", "Reinhard per channel, sRGB"}};
    }
    std::ofstream manifest(dir / "manifest.json");
    manifest << info.dump(2) << '\n';
    manifest.close();
    if (!manifest.good())
    {
        error = "Cannot write manifest.json.";
        return false;
    }
    return true;
}
