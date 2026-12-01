import ICommon;
import IFlags;

public bool RasterGlassEnabled(UBO view)
{
    uint debug = uint(ViewFlagsBits.Meshlet) | uint(ViewFlagsBits.Overdraw) | uint(ViewFlagsBits.BaseColor)
        | uint(ViewFlagsBits.Normal) | uint(ViewFlagsBits.Position) | uint(ViewFlagsBits.Matcap)
        | uint(ViewFlagsBits.LightTiles) | uint(ViewFlagsBits.TextureLOD);
    return (view.dbgViewFlags & debug) == 0 && (view.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0;
}

public bool DrawInOpaquePass(GSInstance instance, UBO view)
{
    return !GSInstanceTransmits(instance) || (instance.type & uint(GSInstanceFlagsBits.MixedTransmission)) != 0 ||
        !RasterGlassEnabled(view);
}

public float RasterAlphaThreshold(uint2 pixel)
{
    uint2 lo = pixel & 1u;
    uint2 hi = (pixel >> 1u) & 1u;
    uint b0 = ((lo.x ^ lo.y) << 1u) | lo.y;
    uint b1 = ((hi.x ^ hi.y) << 1u) | hi.y;
    return (float(b0 * 4u + b1) + 0.5f) / 16.0f;
}
