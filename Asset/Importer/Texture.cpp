#include "Texture.hpp"
#include <bc7enc.h>
#include <mutex>
#include <stb_image_write.h>
void LoadDDS(FTexture& texture, StringView path)
{
    MemoryMappedFile file(path, MemoryMappedAccess::ReadOnly);
    MemoryReader reader(file.Bytes());
    FDeserialize(reader, texture);
}
#include <stb_image.h>
void LoadRGBA8(FTexture& texture, StringView path, bool gamma)
{
    int width, height, channels;
    stbi_uc* imgData = stbi_load(path.data(), &width, &height, &channels, STBI_rgb_alpha);
    UniquePtr<stbi_uc, decltype(&stbi_image_free)> raii(imgData, &stbi_image_free);
    CHECK_MSG(imgData != nullptr, "Failed to load image {}", path);

    texture.Initialize(gamma ? RHIResourceFormat::R8G8B8A8Srgb : RHIResourceFormat::R8G8B8A8Unorm,
                       RHITextureDimension::E2D, width, height);
    texture.bytes.assign(imgData, imgData + width * height * 4);
}
void LoadRGBA8(FTexture& texture, Span<const unsigned char> data, bool gamma)
{
    int width, height, channels;
    stbi_uc* imgData =
        stbi_load_from_memory(data.data(), data.size_bytes(), &width, &height, &channels, STBI_rgb_alpha);
    UniquePtr<stbi_uc, decltype(&stbi_image_free)> raii(imgData, &stbi_image_free);
    CHECK_MSG(imgData != nullptr, "Failed to load image from memory");

    texture.Initialize(gamma ? RHIResourceFormat::R8G8B8A8Srgb : RHIResourceFormat::R8G8B8A8Unorm,
                       RHITextureDimension::E2D, width, height);
    texture.bytes.assign(imgData, imgData + width * height * 4);
}
void LoadHDR(FTexture& texture, StringView path)
{
    int width = 0, height = 0;
    int channels = 0;
    float* imgData = stbi_loadf(path.data(), &width, &height, &channels, STBI_rgb_alpha);
    UniquePtr<float, decltype(&stbi_image_free)> raii(imgData, reinterpret_cast<void(*)(void*)>(&stbi_image_free));
    CHECK_MSG(imgData != nullptr, "Failed to load HDR image {}", path);

    texture.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, width, height);
    const size_t size = width * height * 4 * sizeof(float);
    const auto* bytes = reinterpret_cast<const unsigned char*>(imgData);
    texture.bytes.assign(bytes, bytes + size);
}
void LoadHDR(FTexture& texture, Span<const unsigned char> data)
{
    int width = 0, height = 0;
    int channels = 0;
    float* imgData =
        stbi_loadf_from_memory(data.data(), data.size_bytes(), &width, &height, &channels, STBI_rgb_alpha);
    UniquePtr<float, decltype(&stbi_image_free)> raii(imgData, reinterpret_cast<void(*)(void*)>(&stbi_image_free));
    CHECK_MSG(imgData != nullptr, "Failed to load HDR image from memory");

    texture.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::E2D, width, height);
    const size_t size = width * height * 4 * sizeof(float);
    const auto* bytes = reinterpret_cast<const unsigned char*>(imgData);
    texture.bytes.assign(bytes, bytes + size);
}

void SaveHDR(const float* data, int width, int height, StringView path)
{
    // stbi_write_hdr expects RGB 3-channel data; extract from RGBA 4-channel input
    Vector<float> rgb(static_cast<size_t>(width) * height * 3, GLOBAL_ALLOC);
    for (int i = 0; i < width * height; ++i)
    {
        rgb[i * 3 + 0] = data[i * 4 + 0];
        rgb[i * 3 + 1] = data[i * 4 + 1];
        rgb[i * 3 + 2] = data[i * 4 + 2];
    }
    CHECK_MSG(stbi_write_hdr(path.data(), width, height, 3, rgb.data()),
              "Failed to write HDR image to {}", path);
}

void SavePNG(const unsigned char* data, int width, int height, StringView path)
{
    // stbi_write_png: RGBA 4-channel, stride = width * 4
    CHECK_MSG(stbi_write_png(path.data(), width, height, 4, data, width * 4),
              "Failed to write PNG image to {}", path);
}

FTexture FTexture::EncodeBC7(Allocator* alloc) const
{
    static std::once_flag init;
    std::call_once(init, bc7enc_compress_block_init);
    CHECK(alloc != nullptr);
    CHECK_MSG(GetFormat() == RHIResourceFormat::R8G8B8A8Unorm || GetFormat() == RHIResourceFormat::R8G8B8A8Srgb,
              "Source texture must be R8G8B8A8 format. Got {}", GetFormat());
    FTexture res(alloc);
    RHIResourceFormat dstFormat =
        (GetFormat() == RHIResourceFormat::R8G8B8A8Srgb) ? RHIResourceFormat::Bc7Srgb : RHIResourceFormat::Bc7Unorm;
    res.Initialize(dstFormat, GetDimension(), GetWidth(), GetHeight(), GetDepth(), GetNumMips(), GetNumLayers());
    res.bytes.resize(res.GetSize());

    bc7enc_compress_block_params pack_params;
    bc7enc_compress_block_params_init(&pack_params);
    for (uint32_t layer = 0; layer < GetNumLayers(); ++layer)
    {
        for (uint32_t mip = 0; mip < GetNumMips(); ++mip)
        {
            const uint32_t blockDim = 4;
            Span<const unsigned char> srcData = GetSubresource(mip, layer);
            const uint32_t mipWidth = std::max(1u, GetWidth() >> mip), mipHeight = std::max(1u, GetHeight() >> mip);
            const uint32_t blockX = (mipWidth + blockDim - 1) / blockDim,
                           blockY = (mipHeight + blockDim - 1) / blockDim;
            auto GetBlock = [&](uint32_t x, uint32_t y, unsigned char* block)
            {
                for (uint32_t by = 0; by < blockDim; ++by)
                    for (uint32_t bx = 0; bx < blockDim; ++bx)
                    {
                        uint32_t sx = x * blockDim + bx;
                        uint32_t sy = y * blockDim + by;
                        if (sx < mipWidth && sy < mipHeight)
                        {
                            uint32_t srcIndex = (sy * mipWidth + sx) * 4;
                            uint32_t dstIndex = (by * blockDim + bx) * 4;
                            block[dstIndex + 0] = srcData[srcIndex + 0];
                            block[dstIndex + 1] = srcData[srcIndex + 1];
                            block[dstIndex + 2] = srcData[srcIndex + 2];
                            block[dstIndex + 3] = srcData[srcIndex + 3];
                        }
                    }
            };
            Span<unsigned char> dstData = res.GetSubresource(mip, layer);
            for (uint32_t by = 0; by < blockY; ++by)
            {
                for (uint32_t bx = 0; bx < blockX; ++bx)
                {
                    const uint32_t blockSize = 16;
                    Array<unsigned char, 16 * 4> srcBlock;
                    GetBlock(bx, by, srcBlock.data());
                    Array<unsigned char, 16> compressedBlock;
                    bc7enc_compress_block(compressedBlock.data(), srcBlock.data(), &pack_params);
                    uint32_t dstIndex = (by * blockX + bx) * blockSize;
                    std::memcpy(dstData.data() + dstIndex, compressedBlock.data(), compressedBlock.size());
                }
            }
        }
    }
    return res;
}
