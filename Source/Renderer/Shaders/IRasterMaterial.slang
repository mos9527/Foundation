import ICommon;

// Evaluate after multiplying factor and texture, before any depth, shadow or pick decision.
public float RasterAlpha(GSMaterial m, float alpha)
{
    return m.alphaMode == GSAlphaMode::Discard ? float(alpha >= m.alphaCutoff) : alpha;
}

// Reserve code 1 of the 10-bit metallic channel for unlit. Preserve both endpoints,
// the full normal, the two reactive bits and every 8-bit metallic texture value.
public float PackRasterMetallic(float metallic, bool unlit)
{
    return unlit ? 1.0f / 1023.0f : (metallic <= 1.5f / 1023.0f ? 0 : metallic);
}

public bool RasterUnlit(float4 normalMetallic)
{
    return abs(normalMetallic.z * 1023.0f - 1.0f) < 0.5f;
}
