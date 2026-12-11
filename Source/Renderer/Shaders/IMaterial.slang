import IBSDF;
import IBSSRDF;
import IBxDF;
import IMath;

public interface IMaterial {
    public IBSDF GetSurface();
    public IBSSRDF GetSubsurface();
    public float ProbSampleSurface();
    public float ProbSampleSubsurface();
    public float3 Le(float3 wo);
};

public struct BasicPBRMaterial : IMaterial {
    BasicPBRBSDF surface;
    StubBSSRDF subsurface;
    float3 emission;
    float transmission;
    public __init(float3 baseColor, float metallic, float roughness,
                  float3 emission = float3(0.0f), float transmission = 0.0f, bool diffuseOnly = false,
                  float ior = 1.5f, float3 wo = float3(0, 0, 1), uint32_t ggxLutEIndex = ~0u) {
        this.surface = BasicPBRBSDF(baseColor, metallic, roughness, transmission, diffuseOnly, ior, wo, ggxLutEIndex);
        this.subsurface = StubBSSRDF();
        this.emission = max(float3(0.0f), emission);
        this.transmission = diffuseOnly ? 0.0f : transmission;
    }

    public IBSDF GetSurface() {
        return surface;
    }

    public IBSSRDF GetSubsurface() {
        return subsurface;
    }

    public float ProbSampleSurface() {
        return 1.0f;
    }

    public float ProbSampleSubsurface() {
        return 0.0f;
    }

    public float3 Le(float3 wo) {
        return emission;
    }
};

public struct PrincipledMaterial : IMaterial {
    PrincipledBSDF surface;
    DisneyBurleyBSSRDF subsurface;

    float clearcoatFactor;
    float clearcoatRoughness;
    // Affected by clearcoat, emission categorically should belong to the bottom
    // layer.
    // For BSDF/(future)Light sampling where they'd get added, Le() evaluates the modulated
    // exitance radiance.
    float3 emission;
    uint32_t ggxLutEIndex;
    uint32_t ggxLutEavgIndex;
    bool energyCompensation;

    float pSurface;
    float pSubsurface;

    public __init(
        float3 baseColor,
        float metallic,
        float roughness,
        float ior,
        float specularFactor = 1.0f,
        float transmission = 0.0f,
        bool energyCompensation = true,
        float3 wo = float3(0.0f, 0.0f, 1.0f),
        float subsurfaceWeight = 0.0f,
        float3 subsurfaceColor = float3(1.0f),
        float3 subsurfaceRadius = float3(1.0f, 0.2f, 0.1f),
        float subsurfaceScale = 0.05f,
        float anisotropyStrength = 0.0f,
        float3 specularColorFactor = float3(1.0f),
        uint32_t ggxLutEIndex = ~0u,
        uint32_t ggxLutEavgIndex = ~0u,
        uint32_t ggxLutEIORIndex = ~0u,
        uint32_t ggxLutEIORavgIndex = ~0u,
        uint32_t ggxLutEIORInvIndex = ~0u,
        uint32_t ggxLutEIORInvavgIndex = ~0u,
        float sheenWeight = 0.0f,
        float sheenRoughness = 0.0f,
        float3 sheenTint = float3(1.0f),
        uint32_t sheenLtcIndex = ~0u,
        float clearcoatFactor = 0.0f,
        float clearcoatRoughness = 0.0f,
        float3 emission = float3(0.0f))
    {
        bool hasSubsurfaceProfile = MaxComponent(subsurfaceRadius * subsurfaceScale) > EPS &&
                                    MaxComponent(baseColor * subsurfaceColor) > EPS;
        float activeSubsurface = hasSubsurfaceProfile ? clamp(subsurfaceWeight, 0.0f, 1.0f) : 0.0f;
        float diffuseWeight = 1.0f - activeSubsurface;

        roughness = max(8e-3f, roughness);
        ior = max(1.0f, ior);

        // Keep the subsurface closure in the same energy family as diffuse.
        // Otherwise sampling probability cancels this factor and SSS becomes
        // too strong relative to the white specular component.
        float3 dielF0, dielF90;
        CalcGlossyFresnel(ior, specularFactor, specularColorFactor, dielF0, dielF90);
        metallic = saturate(metallic);
        transmission = saturate(transmission);
        float glossyAlphaX, glossyAlphaY;
        CalcAnisotropicAlpha(roughness, anisotropyStrength, glossyAlphaX, glossyAlphaY);
        TrowbridgeReitzDistribution glossyDistrib = TrowbridgeReitzDistribution(glossyAlphaX, glossyAlphaY);
        float2 glossyLutE = GGXDirectionalAlbedoLut(ggxLutEIndex, wo, roughness, glossyDistrib);
        float glossyLutEavg = GGXAverageAlbedo(ggxLutEavgIndex, roughness, glossyDistrib);
        float sampleGlossy = MaxComponent(GlossyDirectionalReflectance(dielF0, dielF90, glossyLutE, glossyLutEavg, energyCompensation));
        float rawCoat = clamp(MaxComponent(CoatReflectance(clearcoatFactor, clearcoatRoughness, wo, ggxLutEIndex, ggxLutEavgIndex, energyCompensation)), 0.0f, 1.0f);
        float rawUnderCoat = max(1.0f - rawCoat, 0.0f);
        SheenBSDF sampleSheen = SheenBSDF(sheenWeight, sheenRoughness, sheenTint, sheenLtcIndex, wo);
        float rawSheen = rawUnderCoat * (sampleSheen.IsValid() ? clamp(MaxComponent(sampleSheen.Reflectance()), 0.0f, 1.0f) : 0.0f);
        float rawBase = max(rawUnderCoat - rawSheen, 0.0f);
        float opaqueDielectric = rawBase * (1.0f - metallic) * (1.0f - transmission);
        float translucentDielectric = rawBase * (1.0f - metallic) * transmission;
        float rawDiffuseFamily = opaqueDielectric * max(1.0f - sampleGlossy, 0.0f);
        float rawMetal = rawBase * metallic;
        float rawDielSpec = opaqueDielectric * sampleGlossy;
        float rawTrans = translucentDielectric;
        float rawSubsurface = rawDiffuseFamily * activeSubsurface;
        float eventWeightSum = rawDiffuseFamily + rawTrans + rawDielSpec + rawMetal + rawSheen + rawCoat;

        this.surface = PrincipledBSDF(
            baseColor, metallic, roughness, ior, specularFactor, transmission,
            energyCompensation, wo, diffuseWeight, anisotropyStrength, specularColorFactor, ggxLutEIndex, ggxLutEavgIndex, ggxLutEIORIndex, ggxLutEIORavgIndex, ggxLutEIORInvIndex, ggxLutEIORInvavgIndex,
            sheenWeight, sheenRoughness, sheenTint, sheenLtcIndex,
            clearcoatFactor, clearcoatRoughness);
        this.subsurface = DisneyBurleyBSSRDF(
            baseColor * subsurfaceColor * activeSubsurface * rawDiffuseFamily,
            subsurfaceRadius * subsurfaceScale);
        this.emission = max(float3(0.0f), emission);
        this.clearcoatFactor = clearcoatFactor;
        this.clearcoatRoughness = clearcoatRoughness;
        this.ggxLutEIndex = ggxLutEIndex;
        this.ggxLutEavgIndex = ggxLutEavgIndex;
        this.energyCompensation = energyCompensation;

        // Weigh surface/subsurface events by energy
        this.pSubsurface = clamp(eventWeightSum > 0.0f ? rawSubsurface / eventWeightSum : 0.0f, 0.0f, 1.0f);
        this.pSurface = 1.0f - this.pSubsurface;
    }

    public IBSDF GetSurface() {
        return surface;
    }

    public IBSSRDF GetSubsurface() {
        return subsurface;
    }

    public float ProbSampleSurface() {
        return pSurface;
    }

    public float ProbSampleSubsurface() {
        return pSubsurface;
    }

    public float3 Le(float3 wo) {
        return emission * CoatEscape(clearcoatFactor, clearcoatRoughness, wo, ggxLutEIndex, ggxLutEavgIndex, energyCompensation);
    }
};

// Chiang 16
public struct PrincipledHairMaterial : IMaterial {
    HairBSDF surface;
    StubBSSRDF subsurface;
    float3 emission;

    public __init(
        float3 baseColor,
        float betaM,
        float betaN,
        float h = 0.0f,
        float eta = 1.55f,
        float alpha = 2.0f,
        float3 emission = float3(0.0f))
    {
        this.surface = HairBSDF(baseColor, betaM, betaN, h, eta, alpha);
        this.subsurface = StubBSSRDF();
        this.emission = max(float3(0.0f), emission);
    }

    public IBSDF GetSurface() {
        return surface;
    }

    public IBSSRDF GetSubsurface() {
        return subsurface;
    }

    public float ProbSampleSurface() {
        return 1.0f;
    }

    public float ProbSampleSubsurface() {
        return 0.0f;
    }

    public float3 Le(float3 wo) {
        return emission;
    }
};
