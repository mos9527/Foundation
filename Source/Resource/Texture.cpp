#include "Texture.hpp"
#include <limits>
using namespace Foundation::RHI;
using namespace Foundation::Math;
FTexture::FTexture(Allocator* alloc) : bytes(alloc)
{
    magic = DDS_MAGIC;
}

void LoadDDS(FTexture& texture, StringView path)
{
    auto file = AssetBytes::Open(path);
    CHECK_MSG(file, "Cannot map DDS {}", path);
    MemoryReader reader(file.Bytes());
    FDeserialize(reader, texture.magic);
    CHECK(texture.magic == DDS_MAGIC);
    FDeserialize(reader, texture.header);
    texture.header10 = {};
    if (texture.header.ddspf.fourCC == DDSPF_DX10.fourCC) FDeserialize(reader, texture.header10);
    texture.bytes.Borrow(file.Slice(reader.tell(), texture.GetSize()));
}

void FTexture::Initialize(RHIResourceFormat format, RHITextureDimension dimension, uint32_t width, uint32_t height,
                          uint32_t depth, uint32_t mipCount, uint32_t layerCount)
{
    CHECK_MSG(width && height && depth && mipCount && layerCount,
              "Texture dimensions, mip count, and layer count must be non-zero");
    CHECK_MSG(dimension != RHITextureDimension::E1D || (height == 1 && depth == 1),
              "1D textures must have height/depth of 1");
    CHECK_MSG(dimension != RHITextureDimension::E2D || depth == 1, "2D textures must have depth of 1");
    CHECK_MSG(dimension != RHITextureDimension::E3D || layerCount == 1, "3D texture arrays are not supported");
    if (dimension == RHITextureDimension::ECube && layerCount == 1)
        layerCount = 6;
    CHECK_MSG(dimension != RHITextureDimension::ECube || (width == height && depth == 1 && layerCount == 6),
              "Cubemap textures must be square with depth 1 and 6 layers");
    CHECK_MSG(dimension != RHITextureDimension::ECubeArray || (width == height && depth == 1 && layerCount % 6 == 0),
              "Cubemap arrays must be square with depth 1 and a multiple of 6 layers");

    ddsCreateHeader(header, width, height, mipCount, depth);
    ddsSetFormat(header, header10, layerCount, format, dimension);
    bytes.clear();
}
RHITextureDimension FTextureHeader::GetDimension() const
{
    if (header.ddspf.fourCC == DDSPF_DX10.fourCC)
    {
        switch (header10.resourceDimension)
        {
        case DDS_RESOURCE_DIMENSION::DDS_DIMENSION_TEXTURE1D:
            return RHITextureDimension::E1D;
        case DDS_RESOURCE_DIMENSION::DDS_DIMENSION_TEXTURE3D:
            return RHITextureDimension::E3D;
        default:
            return RHITextureDimension::E2D;
        }
    }
    if ((header.flags & DDS_HEADER_FLAGS_VOLUME) || (header.caps2 & DDS_FLAGS_VOLUME))
        return RHITextureDimension::E3D;
    return RHITextureDimension::E2D;
}
RHITextureDimension FTextureHeader::GetViewDimension() const
{
    if ((header.caps2 & DDS_CUBEMAP) || header10.miscFlag == DDS_RESOURCE_MISC_FLAG::DDS_RESOURCE_MISC_TEXTURECUBE)
        return GetNumLayers() > 6 ? RHITextureDimension::ECubeArray : RHITextureDimension::ECube;
    RHITextureDimension dimension = GetDimension();
    if (GetNumLayers() > 1)
    {
        if (dimension == RHITextureDimension::E1D)
            return RHITextureDimension::E1DArray;
        if (dimension == RHITextureDimension::E2D)
            return RHITextureDimension::E2DArray;
    }
    return dimension;
}
uint32_t FTextureHeader::GetDepth() const
{
    return GetDimension() == RHITextureDimension::E3D ? std::max(1u, header.depth) : 1u;
}
RHIResourceFormat FTextureHeader::GetFormat() const
{
    using enum RHIResourceFormat;
    switch (header.ddspf.fourCC)
    {
    case DDSPF_DXT1.fourCC:
        return Bc1RgbaUnorm;
    case DDSPF_DXT2.fourCC:
    case DDSPF_DXT3.fourCC:
        return Bc2Unorm;
    case DDSPF_DXT4.fourCC:
    case DDSPF_DXT5.fourCC:
        return Bc3Unorm;
    case DDSPF_BC4_UNORM.fourCC:
        return Bc4Unorm;
    case DDSPF_BC4_SNORM.fourCC:
        return Bc4Snorm;
    case DDSPF_BC5_UNORM.fourCC:
        return Bc5Unorm;
    case DDSPF_BC5_SNORM.fourCC:
        return Bc5Snorm;
    case DDSPF_DX10.fourCC:
        {
            using enum DXGI_FORMAT;
            switch (header10.dxgiFormat)
            {
            case DXGI_FORMAT_BC1_UNORM:
                return Bc1RgbaUnorm;
            case DXGI_FORMAT_BC1_UNORM_SRGB:
                return Bc1RgbaSrgb;
            case DXGI_FORMAT_BC2_UNORM:
                return Bc2Unorm;
            case DXGI_FORMAT_BC2_UNORM_SRGB:
                return Bc2Srgb;
            case DXGI_FORMAT_BC3_UNORM:
                return Bc3Unorm;
            case DXGI_FORMAT_BC3_UNORM_SRGB:
                return Bc3Srgb;
            case DXGI_FORMAT_BC4_UNORM:
                return Bc4Unorm;
            case DXGI_FORMAT_BC4_SNORM:
                return Bc4Snorm;
            case DXGI_FORMAT_BC5_UNORM:
                return Bc5Unorm;
            case DXGI_FORMAT_BC5_SNORM:
                return Bc5Snorm;
            case DXGI_FORMAT_BC6H_UF16:
                return Bc6HUfloat;
            case DXGI_FORMAT_BC6H_SF16:
                return Bc6HSfloat;
            case DXGI_FORMAT_BC7_UNORM:
                return Bc7Unorm;
            case DXGI_FORMAT_BC7_UNORM_SRGB:
                return Bc7Srgb;
            case DXGI_FORMAT_R8G8B8A8_UNORM:
                return R8G8B8A8Unorm;
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                return R8G8B8A8Srgb;
            case DXGI_FORMAT_R10G10B10A2_UNORM:
                return A2B10G10R10Unorm;
            case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
                return E5B9G9R9Ufloat;
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                return R16G16B16A16SignedFloat;
            case DXGI_FORMAT_B8G8R8A8_UNORM:
                return B8G8R8A8Unrom;
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                return B8G8R8A8Srgb;
            case DXGI_FORMAT_R32_FLOAT:
                return R32SignedFloat;
            case DXGI_FORMAT_R8_UNORM:
                return R8Unorm;
            case DXGI_FORMAT_R16_FLOAT:
                return R16SignedFloat;
            case DXGI_FORMAT_R32G32_FLOAT:
                return R32G32SignedFloat;
            case DXGI_FORMAT_R32G32B32A32_FLOAT:
                return R32G32B32A32SignedFloat;
            default:
                return Undefined;
            }
        }
    default:
        return Undefined;
    }
}
// https://learn.microsoft.com/en-us/windows/win32/direct3ddds/dx-graphics-dds-pguide
uint64_t FTextureHeader::CalculateTextureImageSize(uint32_t width, uint32_t height, uint32_t depth,
                                                   uint32_t mipLevels, uint32_t blockSize, uint32_t blockDim)
{
    uint64_t res = 0;
    while (mipLevels--)
    {
        uint64_t blocksX = (uint64_t(width) + blockDim - 1) / blockDim;
        uint64_t blocksY = (uint64_t(height) + blockDim - 1) / blockDim;
        res += blocksX * blocksY * depth * blockSize;
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
        depth = std::max(1u, depth / 2);
    }
    return res;
}
uint32_t FTextureHeader::GetBlockSize() const
{
    using enum RHIResourceFormat;
    switch (GetFormat())
    {
    case Bc1RgbUnorm:
    case Bc1RgbSrgb:
    case Bc1RgbaUnorm:
    case Bc1RgbaSrgb:
        return 8;
    case Bc2Unorm:
    case Bc2Srgb:
    case Bc3Unorm:
    case Bc3Srgb:
        return 16;
    case Bc4Unorm:
    case Bc4Snorm:
        return 8;
    case Bc5Unorm:
    case Bc5Snorm:
    case Bc6HUfloat:
    case Bc6HSfloat:
    case Bc7Unorm:
    case Bc7Srgb:
        return 16;
    default:
        return 0;
    }
}
uint32_t FTextureHeader::GetBpp() const
{
    using enum RHIResourceFormat;
    switch (GetFormat())
    {
    case R8Unorm:
        return 8;
    case R16SignedFloat:
        return 16;
    case R8G8B8A8Unorm:
    case R8G8B8A8Srgb:
    case B8G8R8A8Unrom:
    case B8G8R8A8Srgb:
    case A2R10G10B10Unorm:
    case A2R10G10B10Snorm:
    case A2B10G10R10Unorm:
    case A2B10G10R10Snorm:
    case E5B9G9R9Ufloat:
        return 32;
    case R32SignedFloat:
        return 32;
    case R32G32SignedFloat:
        return 64;
    case R16G16B16A16Snorm:
    case R16G16B16A16SignedFloat:
        return 64;
    case R32G32B32A32SignedFloat:
        return 128;
    default:
        return 0;
    }
}
uint32_t FTextureHeader::GetSize() const
{
    uint32_t blockSize = GetBlockSize(), blockDim = 4;
    if (!blockSize)
        blockSize = GetBpp() / 8, blockDim = 1;
    uint64_t size = CalculateTextureImageSize(GetWidth(), GetHeight(), GetDepth(), GetNumMips(), blockSize, blockDim) *
                    GetNumLayers();
    CHECK_MSG(size <= std::numeric_limits<uint32_t>::max(), "Texture size {} exceeds addressable range", size);
    return static_cast<uint32_t>(size);
}
size_t FTextureHeader::GetSubresourceSize(uint32_t layer, uint32_t mip) const
{
    CHECK_MSG(layer < GetNumLayers(), "Texture array layer out of range: {} of {}", layer, GetNumLayers());
    CHECK_MSG(mip < GetNumMips(), "Texture mip level out of range: {} of {}", mip, GetNumMips());
    uint32_t blockSize = GetBlockSize(), blockDim = 4;
    if (!blockSize)
        blockSize = GetBpp() / 8, blockDim = 1;
    CHECK_MSG(blockSize && blockDim, "Unsupported texture format {}", GetFormat());
    RHIExtent3D mipExtent = GetMipExtent(mip);
    uint64_t mipSize = CalculateTextureImageSize(mipExtent.x, mipExtent.y, mipExtent.z, 1u, blockSize, blockDim);
    CHECK_MSG(mipSize <= std::numeric_limits<size_t>::max(),
              "Texture subresource size {} exceeds addressable range", mipSize);
    return static_cast<size_t>(mipSize);
}
RHIExtent3D FTextureHeader::GetMipExtent(uint32_t mipLevel) const
{
    return {
        std::max(1u, GetWidth() >> mipLevel),
        GetDimension() == RHITextureDimension::E1D ? 1u : std::max(1u, GetHeight() >> mipLevel),
        GetDimension() == RHITextureDimension::E3D ? std::max(1u, GetDepth() >> mipLevel) : 1u,
    };
}
RHITextureDesc FTextureHeader::GetDesc() const
{
    RHITextureDimension const viewDim = GetViewDimension();
    RHITextureDimension const descDim =
        (viewDim == RHITextureDimension::ECube || viewDim == RHITextureDimension::ECubeArray) ? viewDim : GetDimension();
    return RHITextureDesc{
        .resource = { .shared = true },
        .dimension = descDim,
        .usage = RHITextureUsageBits::TransferDestination | RHITextureUsageBits::SampledImage,
        .extent = GetMipExtent(0),
        .format = GetFormat(),
        .mipLevels = GetNumMips(),
        .arrayLayers = GetDimension() == RHITextureDimension::E3D ? 1u : GetNumLayers()
    };
}
// https://learn.microsoft.com/en-us/windows/win32/direct3ddds/dx-graphics-dds-pguide#using-texture-arrays-in-direct3d-1011
// [Layer 0 Mip 0][Layer 0 Mip 1]...[Layer 0 Mip N][Layer 1 Mip 0]...[Layer 1 Mip N]...
Span<const unsigned char> FTexture::GetSubresource(uint32_t mipLevel, uint32_t arrayLayer) const
{
    uint32_t blockSize = GetBlockSize(), blockDim = 4;
    if (!blockSize)
        blockSize = GetBpp() / 8, blockDim = 1;
    CHECK_MSG(blockSize && blockDim, "Unsupported texture format {}", GetFormat());
    CHECK_MSG(arrayLayer < GetNumLayers(), "Texture array layer out of range: {} of {}", arrayLayer, GetNumLayers());
    CHECK_MSG(mipLevel < GetNumMips(), "Texture mip level out of range: {} of {}", mipLevel, GetNumMips());
    uint64_t layerOffset =
        uint64_t(arrayLayer) * CalculateTextureImageSize(GetWidth(), GetHeight(), GetDepth(), GetNumMips(), blockSize, blockDim);
    uint64_t mipOffset = CalculateTextureImageSize(GetWidth(), GetHeight(), GetDepth(), mipLevel, blockSize, blockDim);
    RHIExtent3D mipExtent = GetMipExtent(mipLevel);
    uint64_t mipSize = CalculateTextureImageSize(mipExtent.x, mipExtent.y, mipExtent.z, 1u, blockSize, blockDim);
    uint64_t offset = layerOffset + mipOffset;
    uint64_t offsetEnd = offset + mipSize;
    CHECK_MSG(offsetEnd <= bytes.size(), "Subresource out of range: layer {}, mip {} (size {}), data size {}",
              arrayLayer, mipLevel, mipSize, bytes.size());
    return {bytes.data() + offset, bytes.data() + offsetEnd};
}
Span<unsigned char> FTexture::GetSubresource(uint32_t mipLevel, uint32_t arrayLayer)
{
    auto* base = bytes.data(); // Materialize a borrowed image before returning writable storage.
    auto sub = std::as_const(*this).GetSubresource(mipLevel, arrayLayer);
    return {base + (sub.data() - base), sub.size()};
}

float4 SampleF32Bilinear(Span<const float4> mip, uint32_t mipW, uint32_t mipH, float u, float v)
{
    float fx = u * mipW - 0.5f, fy = v * mipH - 0.5f;
    int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
    float tx = fx - ix, ty = fy - iy;
    auto Fetch = [&](int x, int y) {
        x = (x + mipW) % mipW; // equirect seam wrap on U; clamp V
        y = std::clamp(y, 0, static_cast<int>(mipH) - 1);
        return mip[static_cast<size_t>(y) * mipW + x];
    };
    float4 c00 = Fetch(ix, iy), c10 = Fetch(ix + 1, iy);
    float4 c01 = Fetch(ix, iy + 1), c11 = Fetch(ix + 1, iy + 1);
    float4 txv(tx), tyv(ty);
    return mix(mix(c00, c10, txv), mix(c01, c11, txv), tyv);
}
float4 SampleF32Trilinear(const float4* const* mips, const uint32_t* mipW, const uint32_t* mipH, uint32_t mipCount,
                          float u, float v, float mip)
{
    float level = std::clamp(mip, 0.0f, static_cast<float>(mipCount - 1));
    uint32_t l0 = static_cast<uint32_t>(std::floor(level));
    uint32_t l1 = std::min(l0 + 1, mipCount - 1);
    float t = level - l0;
    float4 a = SampleF32Bilinear({mips[l0], mipW[l0] * mipH[l0]}, mipW[l0], mipH[l0], u, v);
    float4 b = SampleF32Bilinear({mips[l1], mipW[l1] * mipH[l1]}, mipW[l1], mipH[l1], u, v);
    return mix(a, b, float4(t));
}
float2 EquirectDirectionToUV(float3 dir)
{
    float phi = std::atan2(dir.z, dir.x);
    float theta = std::acos(std::clamp(dir.y, -1.0f, 1.0f));
    return {0.5f + phi * (0.5f / pi<float>()) - std::floor(0.5f + phi * (0.5f / pi<float>())), theta / pi<float>()};
}
float3 EquirectUVToDirection(float2 uv)
{
    float phi = (uv.x - 0.5f) * 2.0f * pi<float>();
    float theta = uv.y * pi<float>();
    float st = std::sin(theta), ct = std::cos(theta);
    return {st * std::cos(phi), ct, st * std::sin(phi)};
}
float3 CubeFaceUVToDirection(uint32_t face, float u, float v)
{
    float qx = 2.0f * u - 1.0f;
    float qy = 2.0f * v - 1.0f;
    switch (face)
    {
    case 0: return normalize(float3(1.0f, -qy, -qx));
    case 1: return normalize(float3(-1.0f, -qy, qx));
    case 2: return normalize(float3(qx, 1.0f, qy));
    case 3: return normalize(float3(qx, -1.0f, -qy));
    case 4: return normalize(float3(qx, -qy, 1.0f));
    default: return normalize(float3(-qx, -qy, -1.0f));
    }
}
void CubeDirectionToFaceUV(float3 dir, uint32_t& face, float& u, float& v)
{
    float ax = std::abs(dir.x), ay = std::abs(dir.y), az = std::abs(dir.z);
    float sc, tc, ma;
    if (ax >= ay && ax >= az)
    {
        ma = ax;
        if (dir.x >= 0.0f) { face = 0; sc = -dir.z; tc = -dir.y; }
        else { face = 1; sc = dir.z; tc = -dir.y; }
    }
    else if (ay >= ax && ay >= az)
    {
        ma = ay;
        if (dir.y >= 0.0f) { face = 2; sc = dir.x; tc = dir.z; }
        else { face = 3; sc = dir.x; tc = -dir.z; }
    }
    else
    {
        ma = az;
        if (dir.z >= 0.0f) { face = 4; sc = dir.x; tc = -dir.y; }
        else { face = 5; sc = -dir.x; tc = -dir.y; }
    }
    float invMa = ma > 0.0f ? 0.5f / ma : 0.0f;
    u = std::clamp(sc * invMa + 0.5f, 0.0f, 1.0f);
    v = std::clamp(tc * invMa + 0.5f, 0.0f, 1.0f);
}
float CubeTexelSolidAngle(uint32_t x, uint32_t y, uint32_t faceSize)
{
    auto area = [](float sx, float sy) { return std::atan2(sx * sy, std::sqrt(sx * sx + sy * sy + 1.0f)); };
    float inv = 2.0f / static_cast<float>(faceSize);
    float x0 = static_cast<float>(x) * inv - 1.0f, x1 = static_cast<float>(x + 1) * inv - 1.0f;
    float y0 = static_cast<float>(y) * inv - 1.0f, y1 = static_cast<float>(y + 1) * inv - 1.0f;
    return area(x0, y0) - area(x0, y1) - area(x1, y0) + area(x1, y1);
}
float4 SampleCubeF32Bilinear(const float4* const faces[6], uint32_t size, float3 dir)
{
    uint32_t face;
    float u, v;
    CubeDirectionToFaceUV(dir, face, u, v);
    float fx = u * size - 0.5f, fy = v * size - 0.5f;
    int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
    float tx = fx - ix, ty = fy - iy;
    int limit = static_cast<int>(size);
    if (ix >= 0 && ix + 1 < limit && iy >= 0 && iy + 1 < limit)
    {
        const float4* f = faces[face];
        float4 c00 = f[static_cast<size_t>(iy) * size + ix];
        float4 c10 = f[static_cast<size_t>(iy) * size + ix + 1];
        float4 c01 = f[static_cast<size_t>(iy + 1) * size + ix];
        float4 c11 = f[static_cast<size_t>(iy + 1) * size + ix + 1];
        return mix(mix(c00, c10, float4(tx)), mix(c01, c11, float4(tx)), float4(ty));
    }
    auto Fetch = [&](int x, int y, bool& corner) -> float4
    {
        bool ox = x < 0 || x >= limit, oy = y < 0 || y >= limit;
        corner = ox && oy;
        if (!ox && !oy)
            return faces[face][static_cast<size_t>(y) * size + x];
        if (corner)
            return float4(0.0f);
        float3 tapDir = CubeFaceUVToDirection(face, (static_cast<float>(x) + 0.5f) / size,
                                              (static_cast<float>(y) + 0.5f) / size);
        uint32_t tf;
        float tu, tv;
        CubeDirectionToFaceUV(tapDir, tf, tu, tv);
        int txIdx = std::clamp(static_cast<int>(tu * size), 0, limit - 1);
        int tyIdx = std::clamp(static_cast<int>(tv * size), 0, limit - 1);
        return faces[tf][static_cast<size_t>(tyIdx) * size + txIdx];
    };
    bool k00, k10, k01, k11;
    float4 c00 = Fetch(ix, iy, k00), c10 = Fetch(ix + 1, iy, k10);
    float4 c01 = Fetch(ix, iy + 1, k01), c11 = Fetch(ix + 1, iy + 1, k11);
    if (k00) c00 = 0.5f * (c10 + c01);
    if (k10) c10 = 0.5f * (c00 + c11);
    if (k01) c01 = 0.5f * (c00 + c11);
    if (k11) c11 = 0.5f * (c10 + c01);
    return mix(mix(c00, c10, float4(tx)), mix(c01, c11, float4(tx)), float4(ty));
}
float4 SampleCubeF32Trilinear(Span<const float4* const> mipFaces, const uint32_t* mipSizes, uint32_t mipCount,
                              float3 dir, float mip)
{
    float level = std::clamp(mip, 0.0f, static_cast<float>(mipCount - 1));
    uint32_t l0 = static_cast<uint32_t>(std::floor(level));
    uint32_t l1 = std::min(l0 + 1, mipCount - 1);
    float t = level - l0;
    float4 a = SampleCubeF32Bilinear(&mipFaces[static_cast<size_t>(l0) * 6u], mipSizes[l0], dir);
    if (l0 == l1 || t <= 0.0f)
        return a;
    float4 b = SampleCubeF32Bilinear(&mipFaces[static_cast<size_t>(l1) * 6u], mipSizes[l1], dir);
    return mix(a, b, float4(t));
}
void FTexture::GenerateMips()
{
    CHECK_MSG(GetNumMips() == 1, "Texture already has mipmaps");
    const RHIResourceFormat format = GetFormat();
    const bool isRGBA8 = format == RHIResourceFormat::R8G8B8A8Unorm || format == RHIResourceFormat::R8G8B8A8Srgb;
    const bool isRGBA32F = format == RHIResourceFormat::R32G32B32A32SignedFloat;
    CHECK_MSG(isRGBA8 || isRGBA32F, "Source texture must be RGBA8 or RGBA32F. Got {}", format);
    uint32_t numMips = std::max(GetWidth(), GetHeight());
    numMips = 1 + static_cast<uint32_t>(std::floor(std::log2(numMips)));
    if (numMips <= GetNumMips())
        return;
    RHITextureDimension dimension = GetViewDimension();
    uint32_t width = GetWidth(), height = GetHeight(), depth = GetDepth(), layerCount = GetNumLayers();
    size_t const mip0Size = GetSubresourceSize(0, 0);
    ddsCreateHeader(header, width, height, numMips, depth);
    ddsSetFormat(header, header10, layerCount, format, dimension);
    bytes.resize(GetSize());
    for (uint32_t layer = layerCount; layer-- > 1;)
        std::memmove(GetSubresource(0, layer).data(), bytes.data() + static_cast<size_t>(layer) * mip0Size, mip0Size);
    auto SrgbToLinear = [&](bool inverse = false /* linear to gamma */)
    {
        for (size_t i = 0; i < bytes.size(); i += 4)
        {
            float r = bytes[i + 0] / 255.0f;
            float g = bytes[i + 1] / 255.0f;
            float b = bytes[i + 2] / 255.0f;
            float a = bytes[i + 3] / 255.0f;
            // https://en.wikipedia.org/wiki/SRGB#Definition

            bytes[i + 0] = static_cast<unsigned char>(std::clamp(r * 255.0f, 0.0f, 255.0f));
            bytes[i + 1] = static_cast<unsigned char>(std::clamp(g * 255.0f, 0.0f, 255.0f));
            bytes[i + 2] = static_cast<unsigned char>(std::clamp(b * 255.0f, 0.0f, 255.0f));
            bytes[i + 3] = static_cast<unsigned char>(std::clamp(a * 255.0f, 0.0f, 255.0f));
        }
    };
    if (format == RHIResourceFormat::R8G8B8A8Srgb)
        SrgbToLinear(false);
    for (uint32_t layer = 0; layer < GetNumLayers(); ++layer)
    {
        for (uint32_t mip = 1; mip < GetNumMips(); ++mip)
        {
            uint32_t srcWidth = std::max(1u, GetWidth() >> (mip - 1)),
                     srcHeight = std::max(1u, GetHeight() >> (mip - 1));
            const uint32_t mipWidth = std::max(1u, GetWidth() >> mip), mipHeight = std::max(1u, GetHeight() >> mip);
            if (isRGBA32F)
            {
                Span<unsigned char> srcRaw = GetSubresource(mip - 1, layer);
                Span<unsigned char> dstRaw = GetSubresource(mip, layer);
                const float4* src = reinterpret_cast<const float4*>(srcRaw.data());
                float4* dst = reinterpret_cast<float4*>(dstRaw.data());
                for (uint32_t y = 0; y < mipHeight; ++y)
                    for (uint32_t x = 0; x < mipWidth; ++x)
                    {
                        float4 acc(0.0f);
                        uint32_t samples = 0;
                        for (uint32_t oy = 0; oy < 2; ++oy)
                            for (uint32_t ox = 0; ox < 2; ++ox)
                            {
                                uint32_t sx = x * 2 + ox, sy = y * 2 + oy;
                                if (sx < srcWidth && sy < srcHeight)
                                    acc += src[sy * srcWidth + sx], ++samples;
                            }
                        dst[y * mipWidth + x] = acc / static_cast<float>(samples);
                    }
            }
            else
            {
                Span<const unsigned char> srcData = GetSubresource(mip - 1, layer);
                Span<unsigned char> dstData = GetSubresource(mip, layer);
                for (uint32_t y = 0; y < mipHeight; ++y)
                    for (uint32_t x = 0; x < mipWidth; ++x)
                    {
                        uint32_t r = 0, g = 0, b = 0, a = 0;
                        uint32_t samples = 0;
                        for (uint32_t oy = 0; oy < 2; ++oy)
                            for (uint32_t ox = 0; ox < 2; ++ox)
                            {
                                uint32_t sx = x * 2 + ox;
                                uint32_t sy = y * 2 + oy;
                                if (sx < srcWidth && sy < srcHeight)
                                {
                                    uint32_t srcIndex = (sy * srcWidth + sx) * 4;
                                    r += srcData[srcIndex + 0];
                                    g += srcData[srcIndex + 1];
                                    b += srcData[srcIndex + 2];
                                    a += srcData[srcIndex + 3];
                                    samples++;
                                }
                            }
                        uint32_t dstIndex = (y * mipWidth + x) * 4;
                        dstData[dstIndex + 0] = static_cast<unsigned char>(r / samples);
                        dstData[dstIndex + 1] = static_cast<unsigned char>(g / samples);
                        dstData[dstIndex + 2] = static_cast<unsigned char>(b / samples);
                        dstData[dstIndex + 3] = static_cast<unsigned char>(a / samples);
                    }
            }
        }
    }
    if (format == RHIResourceFormat::R8G8B8A8Srgb)
        SrgbToLinear(true);
}

FSerializedTexture SerializedFromTexture(FTexture const& source, Allocator* alloc)
{
    FSerializedTexture adaptor(alloc);
    adaptor.magic = source.magic;
    adaptor.header = source.header;
    adaptor.header10 = source.header10;
    uint32_t const layers = adaptor.GetNumLayers();
    uint32_t const mips = adaptor.GetNumMips();
    adaptor.subresources.resize(static_cast<size_t>(layers) * mips);
    const unsigned char* base = source.bytes.data();
    for (uint32_t layer = 0; layer < layers; ++layer)
        for (uint32_t mip = 0; mip < mips; ++mip)
        {
            auto sub = source.GetSubresource(mip, layer);
            FBlobRef ref{};
            ref.offset = static_cast<uint64_t>(sub.data() - base);
            ref.storedSize = sub.size_bytes();
            ref.decodedSize = sub.size_bytes();
            ref.codec = FBlobCodec::None;
            adaptor.subresources[adaptor.GetSubresourceIndex(layer, mip)] = ref;
        }
    return adaptor;
}

