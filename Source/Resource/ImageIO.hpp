#pragma once
#include <Resource/Texture.hpp>

/**
 * Loads a DDS file into a texture
 * @note This is an alias of @ref FSerialize. @ref FTexture is in fact in standard DDS format.
 */
void LoadDDS(FTexture& texture, StringView path);
/**
 * Loads standard image formats (PNG, JPG, etc.) via stb_image
 * into an uncompressed R8G8B8A8 texture
 * @param gamma Whether to load the image as sRGB (true) or linear (false) encoding.
 */
void LoadRGBA8(FTexture& texture, StringView path, bool gamma = true);
/**
 * Loads standard image formats (PNG, JPG, etc.) via stb_image
 * into an uncompressed R8G8B8A8 texture from memory
 * @param gamma Whether to load the image as sRGB (true) or linear (false) encoding.
 */
void LoadRGBA8(FTexture& texture, Span<const unsigned char> data, bool gamma = true);
/**
 * Loads HDR image formats (.hdr) via stb_image into an R32G32B32A32Float texture.
 * Used for environment maps.
 */
void LoadHDR(FTexture& texture, StringView path);
void LoadHDR(FTexture& texture, Span<const unsigned char> data);
/**
 * Saves float RGBA pixel data as an HDR image.
 * Output format is Radiance HDR (stb_image_write), RGB only (alpha discarded).
 * @param data Pointer to float RGBA pixel data (4 floats per pixel).
 * @param width Image width in pixels.
 * @param height Image height in pixels.
 * @param path Output file path.
 */
void SaveHDR(const float* data, int width, int height, StringView path);
/**
 * Saves RGBA8 data as a PNG (.png) file via stb_image_write.
 * @param data Pointer to uint8 RGBA pixel data (4 bytes per pixel).
 * @param width Image width in pixels.
 * @param height Image height in pixels.
 * @param path Output file path.
 */
void SavePNG(const unsigned char* data, int width, int height, StringView path);
