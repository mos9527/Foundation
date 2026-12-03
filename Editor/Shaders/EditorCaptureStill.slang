Texture2D<float4> preview, diffuse, specular;
RWStructuredBuffer<uint> png;
RWStructuredBuffer<float4> hdr;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 size, sourceSize;
    preview.GetDimensions(size.x, size.y);
    if (any(pixel >= size)) return;
    diffuse.GetDimensions(sourceSize.x, sourceSize.y);
    uint2 source = uint2((float2(pixel) + 0.5) * float2(sourceSize) / float2(size));
    uint index = pixel.y * size.x + pixel.x;
    uint4 rgba = uint4(round(saturate(preview[pixel]) * 255.0));
    png[index] = rgba.r | (rgba.g << 8) | (rgba.b << 16) | (rgba.a << 24);
    hdr[index] = float4(diffuse[source].rgb + specular[source].rgb, 1);
}
