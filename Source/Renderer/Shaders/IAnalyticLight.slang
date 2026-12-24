import ILight;
import IMath;
import ICommon;
import IFlags;
import IGPUScene;

// Collapse the emitter to its center for hard shadows. Convert area radiance
// to point intensity using the projected area seen by this receiver.
public GSLight PunctualLight(GSLight light, float3 p)
{
    uint type = GSLightType(light);
    if (type == kGSLightTypeDisk || type == kGSLightTypeRect)
    {
        float3 areaNormal = cross(light.dpdu, light.dpdv);
        if (type == kGSLightTypeDisk)
            areaNormal *= Pi * light.params.x * light.params.y;
        else
            areaNormal *= 4.0f;
        float3 delta = p - light.position;
        float projected = dot(areaNormal, delta) * rsqrt(max(dot(delta, delta), 1e-20f));
        light.power *= GSLightHasFlag(light, uint(GSLightFlagsBits.TwoSided)) ? abs(projected) : max(projected, 0.0f);
        light.flags = (light.flags & ~kGSLightTypeMask) | kGSLightTypePoint;
    }
    light.params.x = 0; // Angular diameter or sphere radius. Keep spot cone angles.
    return light;
}

public GSLight RasterLightForView(GSLight light, uint index, float3 p, uint viewFlags)
{
    // Reserve the finite-emitter sample for the sun; other lights contribute at their centers.
    bool unshadowed = (viewFlags & uint(ViewFlagsBits.RasterSunOnlyShadows)) != 0 &&
                      (index != 1u || GSLightType(light) != kGSLightTypeDirectional);
    if (unshadowed)
        light.flags &= ~uint(GSLightFlagsBits.UseShadow);
    if (unshadowed || (viewFlags & uint(ViewFlagsBits.ForceRasterHardShadows)) != 0)
        light = PunctualLight(light, p);
    return light;
}

public LightLiSample SampleAnalyticLight(GSLight gl, LightSampleContext ctx, float2 u)
{
    SampledSpectrum Lemit = SampledSpectrum(gl.color * gl.power);
    switch (GSLightType(gl)) {
    case kGSLightTypeDirectional: {
        DistantLight light = DistantLight(Lemit, gl.direction, gl.params.x);
        return light.Sample_Li(ctx, u);
    }
    case kGSLightTypePoint: {
        PointLight light = PointLight(Lemit, gl.position, gl.params.x);
        return light.Sample_Li(ctx, u);
    }
    case kGSLightTypeSpot: {
        SpotLight light = SpotLight(Lemit, gl.position, gl.direction,
            acos(gl.params.z), acos(gl.params.y), gl.params.x);
        return light.Sample_Li(ctx, u);
    }
    case kGSLightTypeDisk: {
        DiskLight light = DiskLight(Lemit, gl.position, gl.dpdu, gl.dpdv, gl.params.xy,
                                    GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.TwoSided)));
        return light.Sample_Li(ctx, u);
    }
    case kGSLightTypeRect: {
        RectLight light = RectLight(Lemit, gl.position,
            gl.dpdu, gl.dpdv, GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.TwoSided)));
        return light.Sample_Li(ctx, u);
    }
    default:
        return LightLiSample();
    }
}
