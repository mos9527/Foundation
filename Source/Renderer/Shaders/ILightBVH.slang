import IGPUScene;
import ICommon;
import ILight;
import ILightBVHNode;

// Included after `uniform UBO globalParams` and the gLights/gEmissiveClusters page-table bindings.
UBO GetUBO()
{
    return globalParams;
}

GSLight GetLight(uint lightIndex)
{
    return GSLoad<GSLight>(gLights, GetUBO().lights.offset + lightIndex);
}

#ifndef LIGHT_BVH_ANALYTIC_ONLY
GSEmissiveCluster GetEmissiveCluster(uint clusterIndex)
{
    return GSLoad<GSEmissiveCluster>(gEmissiveClusters, GetUBO().emissiveClusters.offset + clusterIndex);
}
#endif

bool IsClusterSelection(uint selection)
{
    return (selection & kLightSelectionClusterBit) != 0u;
}

uint SelectionIndex(uint selection)
{
    return selection & kLightSelectionIndexMask;
}

uint SelectionEntitySlot(uint selection)
{
    return IsClusterSelection(selection) ? GetUBO().lights.count + SelectionIndex(selection) : selection;
}

ByteAddressBuffer lightBVHNodes;
ByteAddressBuffer lightBVHLightIndices;
ByteAddressBuffer lightBVHBitmasks;

float CosSubClamped(float sinThetaA, float cosThetaA, float sinThetaB, float cosThetaB)
{
    if (cosThetaA > cosThetaB)
        return 1.0f;
    return cosThetaA * cosThetaB + sinThetaA * sinThetaB;
}

float SinSubClamped(float sinThetaA, float cosThetaA, float sinThetaB, float cosThetaB)
{
    if (cosThetaA > cosThetaB)
        return 0.0f;
    return sinThetaA * cosThetaB - cosThetaA * sinThetaB;
}

void BoundSphereSubtendedConeAngle(float3 toCenter, float sqrRadius, out float sinTheta, out float cosTheta)
{
    float dist2 = max(dot(toCenter, toCenter), 1e-12f);
    if (dist2 <= sqrRadius)
    {
        sinTheta = 1.0f;
        cosTheta = 0.0f;
        return;
    }
    float sin2 = clamp(sqrRadius / dist2, 0.0f, 1.0f);
    sinTheta = sqrt(sin2);
    cosTheta = sqrt(max(0.0f, 1.0f - sin2));
}

float BoundCosineTerm(float3 toCenter, float dist2, float3 normalW, float3 extent, out float cosThetaCone)
{
    float sqrRadius = dot(extent, extent);
    float sinThetaCone;
    BoundSphereSubtendedConeAngle(toCenter, sqrRadius, sinThetaCone, cosThetaCone);
    float3 L = toCenter * rsqrt(dist2);
    float cosThetaL = clamp(dot(normalW, L), -1.0f, 1.0f);
    float sinThetaL = sqrt(max(0.0f, 1.0f - cosThetaL * cosThetaL));
    return saturate(CosSubClamped(sinThetaL, cosThetaL, sinThetaCone, cosThetaCone));
}

float ComputeNodeImportance(float3 posW, float3 normalW, bool upperHemisphere, LightBVHNodeAttributes node)
{
    float flux = node.flux;
    float3 toCenter = node.origin - posW;
    float dist2 = max(dot(toCenter, toCenter), 1e-12f);
    float distance = sqrt(dist2);
    float cosThetaBoundingCone = 0.0f;
    float NdotL = BoundCosineTerm(toCenter, dist2, normalW, node.extent, cosThetaBoundingCone);
    if (!upperHemisphere)
        NdotL = 1.0f;

    float orientationWeight = 1.0f;
    float cosConeAngle = node.cosConeAngle;
    if (cosConeAngle != kLightBVHInvalidCosConeAngle && cosConeAngle > 0.0f && distance > 1e-6f)
    {
        float3 dirToAabb = toCenter / distance;
        float sinConeAngle = sqrt(max(0.0f, 1.0f - cosConeAngle * cosConeAngle));
        float cosTheta = dot(node.coneDirection, -dirToAabb);
        float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));
        float sinThetaBoundingCone = sqrt(max(0.0f, 1.0f - cosThetaBoundingCone * cosThetaBoundingCone));
        float cosTheta0 = CosSubClamped(sinTheta, cosTheta, sinConeAngle, cosConeAngle);
        float sinTheta0 = SinSubClamped(sinTheta, cosTheta, sinConeAngle, cosConeAngle);
        float cosThetaPrime = CosSubClamped(sinTheta0, cosTheta0, sinThetaBoundingCone, cosThetaBoundingCone);
        orientationWeight = max(0.0f, cosThetaPrime);
    }

    float halfRadius = max(node.extent.x, max(node.extent.y, node.extent.z));
    distance = max(halfRadius, distance);
    return (flux * NdotL) * orientationWeight / (distance * distance);
}

// Raster enters the analytic child of a mixed finite tree. PT and baking
// start at the shared root, which also includes emissive clusters.
uint FiniteSelectionRoot()
{
#ifdef LIGHT_BVH_ANALYTIC_ONLY
    return GetUBO().lightBVHAnalyticRoot;
#else
    return 0u;
#endif
}

float ComputeFiniteRootImportance(float3 posW, float3 normalW, bool upperHemisphere)
{
    uint index = FiniteSelectionRoot();
    if (index == ~0u || GetUBO().lightBVHValid == 0u || GetUBO().lightBVHNodes.count == 0u)
        return 0.0f;
    LightBVHNodeAttributes root = UnpackLightBVHNode(
        GSLoad<GSLightBVHNode>(lightBVHNodes, GetUBO().lightBVHNodes.offset + index));
    return ComputeNodeImportance(posW, normalW, upperHemisphere, root);
}

// A split sky puts the derived sun in slot 1 before any authored directionals.
// PT keeps the original panorama and skips that slot for both selection and MIS.
uint ExcludedSunCount()
{
#ifdef PT_FULL_ENVIRONMENT
    return GetUBO().envMapSkyIndex != GetUBO().envMapTextureIndex ? 1u : 0u;
#else
    return 0u;
#endif
}

float ComputeDistantNodeImportance(uint nodeIndex, float3 normalW, bool upperHemisphere)
{
    GSLightBVHNode packed = GSLoad<GSLightBVHNode>(lightBVHNodes, nodeIndex);
#ifdef PT_FULL_ENVIRONMENT
    // Only mask the derived leaf. Other directional lights remain in the same tree
    // for sampling and PDF evaluation when the APV sun is chosen explicitly.
    if (ExcludedSunCount() != 0u && LightBVHNodeIsLeaf(packed))
    {
        uint offset = GetUBO().lightBVHLightIndices.offset + LightBVHNodeLightOffset(packed);
        if (GSLoad<uint>(lightBVHLightIndices, offset) == 1u) return 0.f;
    }
#endif
    LightBVHNodeAttributes node = UnpackLightBVHNode(packed);
    float flux = node.flux;
    float NdotL = 1.0f;
    float cosThetaCone = node.cosConeAngle;
    
    if (cosThetaCone != kLightBVHInvalidCosConeAngle && cosThetaCone > 0.0f)
    {
        float cosThetaL = clamp(dot(normalW, node.coneDirection), -1.0f, 1.0f);
        float sinThetaL = sqrt(max(0.0f, 1.0f - cosThetaL * cosThetaL));
        float sinThetaCone = sqrt(max(0.0f, 1.0f - cosThetaCone * cosThetaCone));
        NdotL = saturate(CosSubClamped(sinThetaL, cosThetaL, sinThetaCone, cosThetaCone));
    }
    
    if (!upperHemisphere)
        NdotL = 1.0f; // Disable culling for volumes / non-surface

    return flux * NdotL;
}

bool MixedDistantTree()
{
    // One leaf per light. D directionals use 2D-1 nodes, or 2D+1 with a sky.
    uint directionals = GetUBO().lightBVHDistantIndices.count;
    return directionals > 0u && GetUBO().lightBVHDistantNodes.count == 2u * directionals + 1u;
}

uint DistantSelectionRoot()
{
    uint root = GetUBO().lightBVHDistantNodes.offset;
#ifdef LIGHT_BVH_ANALYTIC_ONLY
    // BuildLightBVH emits the mixed root, sky leaf, then the directional subtree.
    if (MixedDistantTree()) root += 2u;
#endif
    return root;
}

float ComputeDistantRootImportance(float3 normalW, bool upperHemisphere)
{
    GSOffsetCount tree = GetUBO().lightBVHDistantNodes;
    if (tree.count == 0u)
        return 0.0f;

#ifdef LIGHT_BVH_ANALYTIC_ONLY
    if (GetUBO().lightBVHDistantIndices.count == 0u) return 0.0f;
#else
    // The mixed root's full-sphere cone would give even a back-facing sun its entire flux.
    if (MixedDistantTree())
    {
        float sky = ComputeDistantNodeImportance(tree.offset + 1u, normalW, upperHemisphere);
        float sun = ComputeDistantNodeImportance(tree.offset + 2u, normalW, upperHemisphere);
        return sky + sun;
    }
#endif
    return ComputeDistantNodeImportance(DistantSelectionRoot(), normalW, upperHemisphere);
}

float EvalMixtureTotal(float3 posW, float3 normalW, bool upperHemisphere, out float finiteWeight,
                       out float distantWeight)
{
#ifdef LIGHT_BVH_ANALYTIC_ONLY
    // Preserve the conditional sampler when only one analytic subtree exists.
    bool hasFinite = FiniteSelectionRoot() != ~0u;
    bool hasDistant = GetUBO().lightBVHDistantIndices.count > 0u;
    if (!hasFinite || !hasDistant)
    {
        finiteWeight = hasFinite ? 1.0f : 0.0f;
        distantWeight = hasDistant ? 1.0f : 0.0f;
        return finiteWeight + distantWeight;
    }
#endif
    finiteWeight = ComputeFiniteRootImportance(posW, normalW, upperHemisphere);
    distantWeight = ComputeDistantRootImportance(normalW, upperHemisphere);
    return finiteWeight + distantWeight;
}

bool TraverseLightBVH(uint root, float3 posW, float3 normalW, bool upperHemisphere, inout float u, out float pdf,
                      out uint leafNodeIndex)
{
    pdf = 1.0f;
    leafNodeIndex = GetUBO().lightBVHNodes.offset + root;
    uint header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    while ((header & kLightBVHLeafBit) == 0u)
    {
        uint leftIndex = leafNodeIndex + 1u;
        uint rightIndex = GetUBO().lightBVHNodes.offset + header;
        float leftImp = ComputeNodeImportance(
            posW, normalW, upperHemisphere, UnpackLightBVHNode(GSLoad<GSLightBVHNode>(lightBVHNodes, leftIndex)));
        float rightImp = ComputeNodeImportance(
            posW, normalW, upperHemisphere, UnpackLightBVHNode(GSLoad<GSLightBVHNode>(lightBVHNodes, rightIndex)));
        float sum = leftImp + rightImp;
        if (sum <= 0.0f)
            return false;
        float pLeft = leftImp / sum;
        if (u < pLeft)
        {
            u = u / pLeft;
            pdf *= pLeft;
            leafNodeIndex = leftIndex;
        }
        else
        {
            float pRight = 1.0f - pLeft;
            u = (u - pLeft) / pRight;
            pdf *= pRight;
            leafNodeIndex = rightIndex;
        }
        header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    }
    return true;
}

bool TraverseDistantLightBVH(float3 normalW, bool upperHemisphere, inout float u, out float pdf, out uint leafNodeIndex)
{
    pdf = 1.0f;
    leafNodeIndex = DistantSelectionRoot();
    uint header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    while ((header & kLightBVHLeafBit) == 0u)
    {
        uint leftIndex = leafNodeIndex + 1u;
        uint rightIndex = GetUBO().lightBVHNodes.offset + header;
        float leftImp = ComputeDistantNodeImportance(leftIndex, normalW, upperHemisphere);
        float rightImp = ComputeDistantNodeImportance(rightIndex, normalW, upperHemisphere);
        float sum = leftImp + rightImp;
        if (sum <= 0.0f)
            return false;
        float pLeft = leftImp / sum;
        if (u < pLeft)
        {
            u /= pLeft;
            pdf *= pLeft;
            leafNodeIndex = leftIndex;
        }
        else
        {
            float pRight = 1.0f - pLeft;
            u = (u - pLeft) / pRight;
            pdf *= pRight;
            leafNodeIndex = rightIndex;
        }
        header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    }
    return true;
}

// BuildLightBVH splits to one light or emissive cluster per leaf. Its entire
// probability is the traversal probability, including when replaying a path.
uint LeafSelection(uint leafNodeIndex)
{
    GSLightBVHNode node = GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex);
    uint offset = GetUBO().lightBVHLightIndices.offset + LightBVHNodeLightOffset(node);
    return GSLoad<uint>(lightBVHLightIndices, offset);
}

float EvalFiniteTraversalPdf(uint root, float3 posW, float3 normalW, bool upperHemisphere, uint lightIndex, out uint leafNodeIndex)
{
    uint2 bits2 = GSLoad<uint2>(lightBVHBitmasks, GetUBO().firstLightBVHBitmask + SelectionEntitySlot(lightIndex));
    uint64_t bitmask = ((uint64_t)bits2.y << 32) | bits2.x;
    float pdf = 1.0f;
    // Raster can enter the finite tree at its analytic child. The path mask
    // still starts at the shared analytic/emissive root (LSB first).
    if (root != 0u) bitmask >>= 1;
    leafNodeIndex = GetUBO().lightBVHNodes.offset + root;
    uint header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    while ((header & kLightBVHLeafBit) == 0u)
    {
        uint leftIndex = leafNodeIndex + 1u;
        uint rightIndex = GetUBO().lightBVHNodes.offset + header;
        float leftImp = ComputeNodeImportance(
            posW, normalW, upperHemisphere, UnpackLightBVHNode(GSLoad<GSLightBVHNode>(lightBVHNodes, leftIndex)));
        float rightImp = ComputeNodeImportance(
            posW, normalW, upperHemisphere, UnpackLightBVHNode(GSLoad<GSLightBVHNode>(lightBVHNodes, rightIndex)));
        float sum = leftImp + rightImp;
        if (sum <= 0.0f)
            return 0.0f;
        float pLeft = leftImp / sum;
        bool chooseLeft = (bitmask & 1ull) == 0ull;
        if (chooseLeft)
        {
            pdf *= pLeft;
            leafNodeIndex = leftIndex;
        }
        else
        {
            pdf *= (1.0f - pLeft);
            leafNodeIndex = rightIndex;
        }
        bitmask >>= 1;
        header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    }
    return pdf;
}

float EvalDistantTraversalPdf(float3 normalW, bool upperHemisphere, uint lightIndex, out uint leafNodeIndex)
{
    uint2 bits2 = GSLoad<uint2>(lightBVHBitmasks, GetUBO().firstLightBVHBitmask + lightIndex);
    uint64_t bitmask = ((uint64_t)bits2.y << 32) | bits2.x;
    float pdf = 1.0f;
    leafNodeIndex = DistantSelectionRoot();
    // Skip the sky/directional decision when replay starts at the directional child.
    if (leafNodeIndex != GetUBO().lightBVHDistantNodes.offset) bitmask >>= 1;
    uint header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    while ((header & kLightBVHLeafBit) == 0u)
    {
        uint leftIndex = leafNodeIndex + 1u;
        uint rightIndex = GetUBO().lightBVHNodes.offset + header;
        float leftImp = ComputeDistantNodeImportance(leftIndex, normalW, upperHemisphere);
        float rightImp = ComputeDistantNodeImportance(rightIndex, normalW, upperHemisphere);
        float sum = leftImp + rightImp;
        if (sum <= 0.0f)
            return 0.0f;
        float pLeft = leftImp / sum;
        bool chooseLeft = (bitmask & 1ull) == 0ull;
        pdf *= chooseLeft ? pLeft : (1.0f - pLeft);
        leafNodeIndex = chooseLeft ? leftIndex : rightIndex;
        bitmask >>= 1;
        header = LightBVHNodeHeader(GSLoad<GSLightBVHNode>(lightBVHNodes, leafNodeIndex));
    }
    return pdf;
}

uint UniformLightCount(uint localCount)
{
#ifdef LIGHT_BVH_ANALYTIC_ONLY
    return localCount + GetUBO().lightBVHDistantIndices.count;
#else
    return GetUBO().lights.count - ExcludedSunCount() + GetUBO().emissiveClusters.count;
#endif
}

public float EvalLightSelectionPMF(LightSampleContext ctx, uint lightIndex, bool useUniform, uint localCount = 0u)
{
    if (lightIndex == 1u && ExcludedSunCount() != 0u) return 0.f;
    uint index = SelectionIndex(lightIndex);
    bool isCluster = IsClusterSelection(lightIndex);
    if ((!isCluster && index >= GetUBO().lights.count) ||
        (isCluster && index >= GetUBO().emissiveClusters.count))
        return 0.0f;

    if (useUniform)
    {
        uint n = UniformLightCount(localCount);
        return n > 0u ? 1.0f / float(n) : 0.0f;
    }

    float3 posW = ctx.p();
    float3 normalW = ctx.ns;
    bool upperHemisphere = ctx.upperHemisphere;
    float finiteWeight;
    float distantWeight;
    float total = EvalMixtureTotal(posW, normalW, upperHemisphere, finiteWeight, distantWeight);
    if (total <= 0.0f)
        return 0.0f;

    uint type = isCluster ? ~0u : GSLightType(GetLight(index));
    if (!isCluster && (type == kGSLightTypeDirectional || type == kGSLightTypeEnvironment))
    {
        if (distantWeight <= 0.0f || GetUBO().lightBVHDistantNodes.count == 0u)
            return 0.0f;
        uint leafNodeIndex;
        float traversalPdf = EvalDistantTraversalPdf(normalW, upperHemisphere, index, leafNodeIndex);
        if (traversalPdf <= 0.0f) return 0.0f;
        return LeafSelection(leafNodeIndex) == lightIndex ? (distantWeight / total) * traversalPdf : 0.0f;
    }

    if (finiteWeight <= 0.0f || GetUBO().lightBVHValid == 0u)
        return 0.0f;

    uint leafNodeIndex;
    float traversalPdf = EvalFiniteTraversalPdf(FiniteSelectionRoot(), posW, normalW, upperHemisphere,
                                               lightIndex, leafNodeIndex);
    if (traversalPdf <= 0.0f)
        return 0.0f;
    return LeafSelection(leafNodeIndex) == lightIndex ? (finiteWeight / total) * traversalPdf : 0.0f;
}

// The selection probability is conditional on the chosen subtree.
bool SampleFiniteLightSelection(uint root, LightSampleContext ctx, float u, out uint lightIndex, out float selectionPMF)
{
    lightIndex = ~0u;
    selectionPMF = 0.0f;
    uint leaf;
    if (root == ~0u || !TraverseLightBVH(root, ctx.p(), ctx.ns, ctx.upperHemisphere, u, selectionPMF, leaf))
        return false;
    lightIndex = LeafSelection(leaf);
    return selectionPMF > 0.0f;
}

public bool SampleLightSelection(LightSampleContext ctx, float u, out uint lightIndex, out float selectionPMF,
                                 bool useUniform, uint localCount = 0u)
{
    lightIndex = ~0u;
    selectionPMF = 0.0f;
    if (GetUBO().lights.count + GetUBO().emissiveClusters.count == 0u)
        return false;

    if (useUniform)
    {
        uint n = UniformLightCount(localCount);
        if (!n) return false;
        uint entitySlot = min(uint(u * float(n)), n - 1u);
#ifdef LIGHT_BVH_ANALYTIC_ONLY
        // These ranges exclude any emissive clusters and sky between them.
        uint offset = entitySlot < localCount ? GetUBO().lightBVHLightIndices.offset + entitySlot :
                                               GetUBO().lightBVHDistantIndices.offset + (entitySlot - localCount);
        lightIndex = GSLoad<uint>(lightBVHLightIndices, offset);
#else
        if (entitySlot > 0u) entitySlot += ExcludedSunCount();
        uint analyticCount = GetUBO().lights.count;
        lightIndex = entitySlot < analyticCount ? entitySlot : kLightSelectionClusterBit | (entitySlot - analyticCount);
#endif
        selectionPMF = 1.0f / float(n);
        return true;
    }

    float3 posW = ctx.p();
    float3 normalW = ctx.ns;
    bool upperHemisphere = ctx.upperHemisphere;
    float finiteWeight;
    float distantWeight;
    float total = EvalMixtureTotal(posW, normalW, upperHemisphere, finiteWeight, distantWeight);
    if (total <= 0.0f)
        return false;

    float uScaled = u * total;
    // Distant light path
    if (distantWeight > 0.0f && uScaled < distantWeight)
    {
        float uDistant = saturate(uScaled / distantWeight);
        float traversalPdf;
        uint leafNodeIndex;
        if (!TraverseDistantLightBVH(normalW, upperHemisphere, uDistant, traversalPdf, leafNodeIndex))
            return false;
        lightIndex = LeafSelection(leafNodeIndex);
        selectionPMF = (distantWeight / total) * traversalPdf;
        return selectionPMF > 0.0f;
    }

    // Finite light path
    if (finiteWeight <= 0.0f)
        return false;

    float uFinite = saturate((uScaled - distantWeight) / finiteWeight);
    if (!SampleFiniteLightSelection(FiniteSelectionRoot(), ctx, uFinite, lightIndex, selectionPMF))
        return false;
    selectionPMF *= finiteWeight / total;
    return selectionPMF > 0.0f;
}
