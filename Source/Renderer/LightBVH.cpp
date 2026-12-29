#include "LightBVH.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>
#include <numbers>

namespace
{
struct AABB
{
    float3 minPoint{std::numeric_limits<float>::max()};
    float3 maxPoint{std::numeric_limits<float>::lowest()};

    bool valid() const { return all(lessThanEqual(minPoint, maxPoint)); }
    float3 center() const { return (minPoint + maxPoint) * 0.5f; }
    float3 extent() const { return maxPoint - minPoint; }
    float area() const
    {
        float3 d = extent();
        return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
    }

    AABB& operator|=(float3 const& p)
    {
        minPoint = min(minPoint, p);
        maxPoint = max(maxPoint, p);
        return *this;
    }

    AABB& operator|=(AABB const& other)
    {
        if (!other.valid())
            return *this;
        minPoint = min(minPoint, other.minPoint);
        maxPoint = max(maxPoint, other.maxPoint);
        return *this;
    }
};

struct Range
{
    uint32_t begin = 0;
    uint32_t end = 0;
    uint32_t middle() const { return (begin + end) / 2u; }
    uint32_t length() const { return end - begin; }
};

struct SplitResult
{
    uint32_t axis = ~0u;
    uint32_t lightIndex = ~0u;
    bool isValid() const { return axis != ~0u && lightIndex != ~0u; }
};

struct LightSortData
{
    AABB bounds;
    float3 center{};
    float3 coneDirection{};
    float cosConeAngle = 1.0f;
    float flux = 0.0f;
    uint32_t lightIndex = ~0u;
    uint32_t entitySlot = ~0u;
};

struct BuildingData
{
    Allocator* alloc;
    Vector<LightBVHNode>& nodes;
    Vector<LightSortData> lightsData;
    Vector<uint32_t> lightIndices;
    Vector<uint64_t> lightBitmasks;

    BuildingData(Vector<LightBVHNode>& bvhNodes, Allocator* allocator) :
        alloc(allocator), nodes(bvhNodes), lightsData(allocator), lightIndices(allocator), lightBitmasks(allocator)
    {
    }
};

float safeACos(float v)
{
    return std::acos(std::clamp(v, -1.0f, 1.0f));
}

float computeCosConeAngle(float3 const& coneDir, float cosTheta, float3 const& otherConeDir, float cosOtherTheta)
{
    if (cosTheta == kLightBVHInvalidCosConeAngle || cosOtherTheta == kLightBVHInvalidCosConeAngle)
        return kLightBVHInvalidCosConeAngle;

    float const currentAngle = safeACos(cosTheta);
    float const otherAngle = safeACos(dot(coneDir, otherConeDir)) + safeACos(cosOtherTheta);
    float const resultAngle = std::max(currentAngle, otherAngle);
    return resultAngle < std::numbers::pi_v<float> ? std::cos(resultAngle) : kLightBVHInvalidCosConeAngle;
}

float3 coneUnionOld(float3 aDir, float aCosTheta, float3 bDir, float bCosTheta, float& cosResult)
{
    float3 dir = aDir + bDir;
    if (aCosTheta == kLightBVHInvalidCosConeAngle || bCosTheta == kLightBVHInvalidCosConeAngle ||
        all(equal(dir, float3(0.0f))))
    {
        cosResult = kLightBVHInvalidCosConeAngle;
        return float3(0.0f);
    }

    dir = normalize(dir);
    float const aDiff = safeACos(dot(dir, aDir));
    float const bDiff = safeACos(dot(dir, bDir));
    float const resultAngle = std::max(aDiff + safeACos(aCosTheta), bDiff + safeACos(bCosTheta));
    if (resultAngle >= std::numbers::pi_v<float>)
    {
        cosResult = kLightBVHInvalidCosConeAngle;
        return float3(0.0f);
    }
    cosResult = std::cos(resultAngle);
    return dir;
}

float aabbVolume(AABB const& bb, float epsilon)
{
    if (!bb.valid())
        return -std::numeric_limits<float>::infinity();
    float3 dims = max(float3(epsilon), bb.extent());
    return dims.x * dims.y * dims.z;
}

float evalSAH(AABB const& bounds, uint32_t lightCount, LightBVHOptions const& parameters)
{
    float aabbCost = bounds.valid() ? (parameters.useVolumeOverSA ? aabbVolume(bounds, parameters.volumeEpsilon)
                                                                  : bounds.area())
                                    : 0.0f;
    return aabbCost * static_cast<float>(lightCount);
}

float computeOrientationCost(float theta_o)
{
    float theta_w = std::min(theta_o + std::numbers::pi_v<float> * 0.5f, std::numbers::pi_v<float>);
    float sin_theta_o = std::sin(theta_o);
    float cos_theta_o = std::cos(theta_o);
    return 2.0f * std::numbers::pi_v<float> * (1.0f - cos_theta_o) +
           0.5f * std::numbers::pi_v<float> *
               (2.0f * theta_w * sin_theta_o - std::cos(theta_o - 2.0f * theta_w) - 2.0f * theta_o * sin_theta_o +
                cos_theta_o);
}

float evalSAOH(AABB const& bounds, float flux, float cosTheta, LightBVHOptions const& parameters)
{
    float fluxCost = parameters.usePreintegration ? flux : 1.0f;
    float aabbCost = bounds.valid() ? (parameters.useVolumeOverSA ? aabbVolume(bounds, parameters.volumeEpsilon)
                                                                  : bounds.area())
                                    : 0.0f;
    float theta = cosTheta != kLightBVHInvalidCosConeAngle ? safeACos(cosTheta) : std::numbers::pi_v<float>;
    float orientationCost = parameters.useLightingCones ? computeOrientationCost(theta) : 1.0f;
    return fluxCost * aabbCost * orientationCost;
}

float3 computeLightingCone(Range const& lightRange, BuildingData const& data, float& cosTheta)
{
    float3 coneDirection{};
    cosTheta = kLightBVHInvalidCosConeAngle;

    float3 coneDirectionSum{};
    for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
        coneDirectionSum += data.lightsData[i].coneDirection;

    if (length(coneDirectionSum) >= FLT_MIN)
    {
        coneDirection = normalize(coneDirectionSum);
        cosTheta = 1.0f;
        for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
        {
            LightSortData const& ld = data.lightsData[i];
            cosTheta = computeCosConeAngle(coneDirection, cosTheta, ld.coneDirection, ld.cosConeAngle);
        }
    }
    return coneDirection;
}

float3 computeLightingConesInternal(uint32_t nodeIndex, BuildingData& data, float& cosConeAngle)
{
    if (!LightBVHNodeIsLeaf(data.nodes[nodeIndex]))
    {
        uint32_t leftIndex = nodeIndex + 1u;
        uint32_t rightIndex = LightBVHNodeRightChild(data.nodes[nodeIndex]);

        float leftCos = kLightBVHInvalidCosConeAngle;
        float3 leftDir = computeLightingConesInternal(leftIndex, data, leftCos);
        float rightCos = kLightBVHInvalidCosConeAngle;
        float3 rightDir = computeLightingConesInternal(rightIndex, data, rightCos);

        float3 coneDirection = coneUnionOld(leftDir, leftCos, rightDir, rightCos, cosConeAngle);
        data.nodes[nodeIndex].cosConeAngle = cosConeAngle;
        data.nodes[nodeIndex].coneDirection = coneDirection;
        return coneDirection;
    }

    cosConeAngle = data.nodes[nodeIndex].cosConeAngle;
    return data.nodes[nodeIndex].coneDirection;
}

SplitResult computeSplitWithEqual(BuildingData const&, Range const& lightRange, AABB const& nodeBounds,
                                  LightBVHOptions const&)
{
    float3 dimensions = nodeBounds.extent();
    uint32_t dimension = dimensions.z >= dimensions.x && dimensions.z >= dimensions.y
                             ? 2u
                             : (dimensions.y >= dimensions.x ? 1u : 0u);
    SplitResult result;
    result.axis = dimension;
    result.lightIndex = lightRange.middle();
    return result;
}

SplitResult computeSplitWithBinnedSAH(BuildingData const& data, Range const& lightRange, AABB const& nodeBounds,
                                      LightBVHOptions const& parameters)
{
    struct Bin
    {
        AABB bounds;
        uint32_t lightCount = 0;

        Bin& operator|=(LightSortData const& light)
        {
            bounds |= light.bounds;
            ++lightCount;
            return *this;
        }

        Bin& operator|=(Bin const& rhs)
        {
            bounds |= rhs.bounds;
            lightCount += rhs.lightCount;
            return *this;
        }
    };

    Pair<float, SplitResult> overallBest = {std::numeric_limits<float>::infinity(), {}};
    Vector<Bin> bins(parameters.binCount, data.alloc);
    Vector<float> costs(parameters.binCount - 1u, data.alloc);

    auto binAlongDimension = [&](uint32_t dimension)
    {
        auto getBinId = [&](LightSortData const& ld)
        {
            float bmin = nodeBounds.minPoint[dimension];
            float bmax = nodeBounds.maxPoint[dimension];
            float w = bmax - bmin;
            float scale = w > FLT_MIN ? static_cast<float>(parameters.binCount) / w : 0.0f;
            float p = ld.bounds.center()[dimension];
            return std::min(static_cast<uint32_t>((p - bmin) * scale), parameters.binCount - 1u);
        };

        for (Bin& bin : bins)
            bin = Bin{};
        for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
            bins[getBinId(data.lightsData[i])] |= data.lightsData[i];

        Bin total{};
        for (size_t i = 0; i < costs.size(); ++i)
        {
            total |= bins[i];
            costs[i] = evalSAH(total.bounds, total.lightCount, parameters);
        }
        total = Bin{};
        for (size_t i = costs.size(); i > 0; --i)
        {
            total |= bins[i];
            costs[i - 1] += evalSAH(total.bounds, total.lightCount, parameters);
        }

        Pair<float, SplitResult> axisBest = {std::numeric_limits<float>::infinity(),
                                                  SplitResult{dimension, 0}};
        for (uint32_t i = 0, lightIdx = lightRange.begin; i < costs.size(); ++i)
        {
            lightIdx += bins[i].lightCount;
            if (costs[i] < axisBest.first)
                axisBest = {costs[i], SplitResult{dimension, lightIdx}};
        }
        if (axisBest.second.lightIndex == lightRange.begin || axisBest.second.lightIndex == lightRange.end)
            return;
        if (axisBest.first < overallBest.first)
            overallBest = axisBest;
    };

    if (parameters.splitAlongLargest)
    {
        float3 dimensions = nodeBounds.extent();
        uint32_t largest = dimensions.z >= dimensions.x && dimensions.z >= dimensions.y
                               ? 2u
                               : (dimensions.y >= dimensions.x ? 1u : 0u);
        binAlongDimension(largest);
    }
    else
    {
        for (uint32_t dimension = 0; dimension < 3; ++dimension)
            binAlongDimension(dimension);
    }

    if (!overallBest.second.isValid())
        return computeSplitWithEqual(data, lightRange, nodeBounds, parameters);
    return overallBest.second;
}

SplitResult computeSplitWithBinnedSAOH(BuildingData const& data, Range const& lightRange, AABB const& nodeBounds,
                                       LightBVHOptions const& parameters)
{
    struct Bin
    {
        AABB bounds;
        uint32_t lightCount = 0;
        float flux = 0.0f;
        float3 coneDirection{};
        float cosConeAngle = 1.0f;

        Bin& operator|=(LightSortData const& light)
        {
            bounds |= light.bounds;
            ++lightCount;
            flux += light.flux;
            coneDirection += light.coneDirection;
            return *this;
        }

        Bin& operator|=(Bin const& rhs)
        {
            bounds |= rhs.bounds;
            lightCount += rhs.lightCount;
            flux += rhs.flux;
            coneDirection += rhs.coneDirection;
            return *this;
        }
    };

    float3 dimensions = nodeBounds.extent();
    uint32_t largestDimension = dimensions.z >= dimensions.x && dimensions.z >= dimensions.y
                                    ? 2u
                                    : (dimensions.y >= dimensions.x ? 1u : 0u);

    Pair<float, SplitResult> overallBest = {std::numeric_limits<float>::infinity(), {}};
    Vector<Bin> bins(parameters.binCount, data.alloc);
    Vector<float> costs(parameters.binCount - 1u, data.alloc);

    auto binAlongDimension = [&](uint32_t dimension)
    {
        auto getBinId = [&](LightSortData const& ld)
        {
            float bmin = nodeBounds.minPoint[dimension];
            float bmax = nodeBounds.maxPoint[dimension];
            float w = bmax - bmin;
            float scale = w > FLT_MIN ? static_cast<float>(parameters.binCount) / w : 0.0f;
            float p = ld.bounds.center()[dimension];
            return std::min(static_cast<uint32_t>((p - bmin) * scale), parameters.binCount - 1u);
        };

        for (Bin& bin : bins)
            bin = Bin{};
        for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
            bins[getBinId(data.lightsData[i])] |= data.lightsData[i];

        for (Bin& bin : bins)
        {
            bin.cosConeAngle = length(bin.coneDirection) < FLT_MIN ? kLightBVHInvalidCosConeAngle : 1.0f;
            if (bin.cosConeAngle != kLightBVHInvalidCosConeAngle)
                bin.coneDirection = normalize(bin.coneDirection);
        }
        for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
        {
            LightSortData const& ld = data.lightsData[i];
            Bin& bin = bins[getBinId(ld)];
            bin.cosConeAngle = computeCosConeAngle(bin.coneDirection, bin.cosConeAngle, ld.coneDirection,
                                                   ld.cosConeAngle);
        }

        Bin total{};
        for (size_t i = 0; i < costs.size(); ++i)
        {
            total |= bins[i];
            float cosTheta = kLightBVHInvalidCosConeAngle;
            if (length(total.coneDirection) >= FLT_MIN)
            {
                cosTheta = 1.0f;
                float3 coneDir = normalize(total.coneDirection);
                for (size_t j = 0; j <= i; ++j)
                    cosTheta = computeCosConeAngle(coneDir, cosTheta, bins[j].coneDirection, bins[j].cosConeAngle);
            }
            costs[i] = evalSAOH(total.bounds, total.flux, cosTheta, parameters);
        }

        total = Bin{};
        for (size_t i = costs.size(); i > 0; --i)
        {
            total |= bins[i];
            float cosTheta = kLightBVHInvalidCosConeAngle;
            if (length(total.coneDirection) >= FLT_MIN)
            {
                cosTheta = 1.0f;
                float3 coneDir = normalize(total.coneDirection);
                for (size_t j = i; j <= costs.size(); ++j)
                    cosTheta = computeCosConeAngle(coneDir, cosTheta, bins[j].coneDirection, bins[j].cosConeAngle);
            }
            costs[i - 1] += evalSAOH(total.bounds, total.flux, cosTheta, parameters);
        }

        Pair<float, SplitResult> axisBest = {std::numeric_limits<float>::infinity(),
                                                  SplitResult{dimension, 0}};
        for (uint32_t i = 0, lightIdx = lightRange.begin; i < costs.size(); ++i)
        {
            lightIdx += bins[i].lightCount;
            if (costs[i] < axisBest.first)
                axisBest = {costs[i], SplitResult{dimension, lightIdx}};
        }
        axisBest.first *= dimensions[largestDimension] / std::max(dimensions[dimension], FLT_MIN);
        if (axisBest.second.lightIndex == lightRange.begin || axisBest.second.lightIndex == lightRange.end)
            return;
        if (axisBest.first < overallBest.first)
            overallBest = axisBest;
    };

    if (parameters.splitAlongLargest)
        binAlongDimension(largestDimension);
    else
    {
        for (uint32_t dimension = 0; dimension < 3; ++dimension)
            binAlongDimension(dimension);
    }

    if (!overallBest.second.isValid())
        return computeSplitWithEqual(data, lightRange, nodeBounds, parameters);
    return overallBest.second;
}

using SplitFn = SplitResult (*)(BuildingData const&, Range const&, AABB const&, LightBVHOptions const&);

SplitFn getSplitFunction(LightBVHSplitHeuristic heuristic)
{
    switch (heuristic)
    {
    case LightBVHSplitHeuristic::Equal:
        return computeSplitWithEqual;
    case LightBVHSplitHeuristic::BinnedSAH:
        return computeSplitWithBinnedSAH;
    case LightBVHSplitHeuristic::BinnedSAOH:
    default:
        return computeSplitWithBinnedSAOH;
    }
}

uint32_t buildInternal(LightBVHOptions const& options, SplitFn splitHeuristic, uint64_t bitmask, uint32_t depth,
                       Range const& lightRange, BuildingData& data, uint32_t presortedSplit = 0)
{
    CHECK(lightRange.begin < lightRange.end);

    float nodeFlux = 0.0f;
    AABB nodeBounds;
    for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
    {
        nodeBounds |= data.lightsData[i].bounds;
        nodeFlux += data.lightsData[i].flux;
    }
    CHECK(nodeBounds.valid());

    uint32_t middle = presortedSplit;
    if (middle == 0 && lightRange.length() > 1u)
    {
        SplitResult splitResult = splitHeuristic(data, lightRange, nodeBounds, options);
        CHECK(splitResult.isValid());
        CHECK(lightRange.begin < splitResult.lightIndex && splitResult.lightIndex < lightRange.end);
        middle = splitResult.lightIndex;
        auto comp = [dim = splitResult.axis](LightSortData const& a, LightSortData const& b)
        { return a.bounds.center()[dim] < b.bounds.center()[dim]; };
        std::nth_element(data.lightsData.begin() + lightRange.begin, data.lightsData.begin() + splitResult.lightIndex,
                         data.lightsData.begin() + lightRange.end, comp);
    }
    if (middle != 0)
    {
        uint32_t nodeIndex = static_cast<uint32_t>(data.nodes.size());
        data.nodes.push_back({});
        LightBVHNode& node = data.nodes.back();
        LightBVHNodeSetAABB(node, nodeBounds.minPoint, nodeBounds.maxPoint);
        node.flux = nodeFlux;
        node.coneDirection = float3(0.0f);
        node.cosConeAngle = kLightBVHInvalidCosConeAngle;

        CHECK_MSG(depth < kLightBVHMaxDepth, "Light BVH depth {} exceeds max {}", depth + 1u, kLightBVHMaxDepth);

        uint32_t leftIndex =
            buildInternal(options, splitHeuristic, bitmask | (0ull << depth), depth + 1u,
                          Range{lightRange.begin, middle}, data);
        uint32_t rightIndex =
            buildInternal(options, splitHeuristic, bitmask | (1ull << depth), depth + 1u,
                          Range{middle, lightRange.end}, data);
        CHECK(leftIndex == nodeIndex + 1u);
        LightBVHNodeSetInternal(data.nodes[nodeIndex], rightIndex);
        return nodeIndex;
    }

    // Shader selection and PMF replay both rely on exactly one entity per leaf.
    CHECK(lightRange.length() == 1u);
    uint32_t nodeIndex = static_cast<uint32_t>(data.nodes.size());
    data.nodes.push_back({});
    LightBVHNode& node = data.nodes.back();
    LightBVHNodeSetAABB(node, nodeBounds.minPoint, nodeBounds.maxPoint);
    node.flux = nodeFlux;
    float cosTheta = kLightBVHInvalidCosConeAngle;
    node.coneDirection = computeLightingCone(lightRange, data, cosTheta);
    node.cosConeAngle = cosTheta;

    uint32_t lightCount = lightRange.length();
    uint32_t lightOffset = static_cast<uint32_t>(data.lightIndices.size());
    CHECK(lightCount < kLightBVHMaxLightsPerLeaf);
    CHECK(lightOffset < kLightBVHMaxLightOffset);
    LightBVHNodeSetLeaf(node, lightCount, lightOffset);

    for (uint32_t i = lightRange.begin; i < lightRange.end; ++i)
    {
        uint32_t globalIndex = data.lightsData[i].lightIndex;
        data.lightIndices.push_back(globalIndex);
        data.lightBitmasks[data.lightsData[i].entitySlot] = bitmask;
    }
    return nodeIndex;
}

void finalizeNodeIndices(LightBVHBuild& bvh)
{
    if (!bvh.valid || bvh.nodes.empty())
        return;

    CHECK(bvh.allocator);
    bvh.stats = {};
    bvh.stats.byteSize = static_cast<uint32_t>(bvh.nodes.size() * sizeof(GSLightBVHNode));
    bvh.stats.finiteLightCount = static_cast<uint32_t>(bvh.lightIndices.size());
    bvh.stats.globalLightCount = static_cast<uint32_t>(bvh.globalLightIndices.size());
    bvh.stats.minDepth = std::numeric_limits<uint32_t>::max();

    Vector<uint32_t> nodeCountPerLevel(bvh.allocator);
    Stack<Pair<uint32_t, uint32_t>> stack(bvh.allocator);
    stack.push({0u, 0u});
    while (!stack.empty())
    {
        auto [nodeIndex, depth] = stack.top();
        stack.pop();
        if (nodeCountPerLevel.size() <= depth)
            nodeCountPerLevel.resize(depth + 1u, 0u);
        ++nodeCountPerLevel[depth];

        if (LightBVHNodeIsLeaf(bvh.nodes[nodeIndex]))
        {
            ++bvh.stats.leafNodeCount;
            bvh.stats.treeHeight = std::max(bvh.stats.treeHeight, depth);
            bvh.stats.minDepth = std::min(bvh.stats.minDepth, depth);
        }
        else
        {
            ++bvh.stats.internalNodeCount;
            stack.push({nodeIndex + 1u, depth + 1u});
            stack.push({LightBVHNodeRightChild(bvh.nodes[nodeIndex]), depth + 1u});
        }
    }
    (void)nodeCountPerLevel;
    if (bvh.stats.leafNodeCount == 0)
        bvh.stats.minDepth = 0;

    bvh.refitLevels.assign(bvh.stats.treeHeight + 1u, {});
    bvh.refitLevels.back().count = bvh.stats.leafNodeCount;
    stack.push({0u, 0u});
    while (!stack.empty())
    {
        auto [nodeIndex, depth] = stack.top();
        stack.pop();
        if (!LightBVHNodeIsLeaf(bvh.nodes[nodeIndex]))
        {
            ++bvh.refitLevels[depth].count;
            stack.push({nodeIndex + 1u, depth + 1u});
            stack.push({LightBVHNodeRightChild(bvh.nodes[nodeIndex]), depth + 1u});
        }
    }

    Vector<uint32_t> perDepthOffset(bvh.refitLevels.size(), 0u, bvh.allocator);
    for (size_t i = 1; i < bvh.refitLevels.size(); ++i)
    {
        uint32_t current = bvh.refitLevels[i - 1].offset + bvh.refitLevels[i - 1].count;
        perDepthOffset[i] = bvh.refitLevels[i].offset = current;
    }

    bvh.nodeIndices.assign(bvh.stats.internalNodeCount + bvh.stats.leafNodeCount, 0u);
    stack.push({0u, 0u});
    while (!stack.empty())
    {
        auto [nodeIndex, depth] = stack.top();
        stack.pop();
        if (LightBVHNodeIsLeaf(bvh.nodes[nodeIndex]))
            bvh.nodeIndices[perDepthOffset.back()++] = nodeIndex;
        else
        {
            bvh.nodeIndices[perDepthOffset[depth]++] = nodeIndex;
            stack.push({nodeIndex + 1u, depth + 1u});
            stack.push({LightBVHNodeRightChild(bvh.nodes[nodeIndex]), depth + 1u});
        }
    }
}
} // namespace

namespace
{
void ComputeDirectionalLightBounds(GSLight const& light, float3& aabbMin, float3& aabbMax, float3& center,
                                   float3& coneDirection, float& cosConeAngle)
{
    CHECK(length(light.direction) > FLT_MIN);
    coneDirection = -normalize(light.direction);
    float angularRadius = std::max(std::abs(light.params.x) * 0.5f, kLightBVHMinSunAngularRadius);
    float extent = std::sin(std::min(angularRadius, std::numbers::pi_v<float> * 0.5f));
    aabbMin = coneDirection - float3(extent);
    aabbMax = coneDirection + float3(extent);
    center = coneDirection;
    cosConeAngle = std::cos(std::min(angularRadius, std::numbers::pi_v<float>));
}

void ComputeEnvironmentLightBounds(float3& aabbMin, float3& aabbMax, float3& center, float3& coneDirection,
                                   float& cosConeAngle)
{    
    coneDirection = float3(0.0f, 0.0f, 1.0f);
    cosConeAngle = kLightBVHInvalidCosConeAngle;
    center = coneDirection;
    aabbMin = float3(-1.0f);
    aabbMax = float3(1.0f);
}
} // namespace

void ComputeAnalyticalLightBounds(GSLight const& light, float3& aabbMin, float3& aabbMax, float3& center,
                                  float3& coneDirection, float& cosConeAngle)
{
    uint32_t type = GSLightTypeCPU(light);
    center = light.position;
    coneDirection = float3(0.0f);
    cosConeAngle = kLightBVHInvalidCosConeAngle;

    if (type == kGSLightTypePoint)
    {
        float radius = std::max(light.params.x, 1e-3f);
        aabbMin = light.position - float3(radius);
        aabbMax = light.position + float3(radius);
        return;
    }
    if (type == kGSLightTypeSpot)
    {
        float radius = std::max(light.params.x, 1e-3f);
        aabbMin = light.position - float3(radius);
        aabbMax = light.position + float3(radius);
        coneDirection = normalize(light.direction);
        cosConeAngle = std::clamp(light.params.z, -1.0f, 1.0f);
        return;
    }
    if (type == kGSLightTypeDisk)
    {
        float3 u = light.dpdu * light.params.x;
        float3 v = light.dpdv * light.params.y;
        AABB bounds;
        bounds |= light.position + u + v;
        bounds |= light.position + u - v;
        bounds |= light.position - u + v;
        bounds |= light.position - u - v;
        aabbMin = bounds.minPoint;
        aabbMax = bounds.maxPoint;
        center = light.position;
        if ((light.flags & to_integer(GSLightFlagsBits::TwoSided)) == 0u)
        {
            coneDirection = normalize(light.direction);
            cosConeAngle = 1.0f;
        }
        return;
    }
    if (type == kGSLightTypeRect)
    {
        AABB bounds;
        bounds |= light.position + light.dpdu + light.dpdv;
        bounds |= light.position + light.dpdu - light.dpdv;
        bounds |= light.position - light.dpdu + light.dpdv;
        bounds |= light.position - light.dpdu - light.dpdv;
        aabbMin = bounds.minPoint;
        aabbMax = bounds.maxPoint;
        center = light.position;
        if ((light.flags & to_integer(GSLightFlagsBits::TwoSided)) == 0u)
        {
            coneDirection = normalize(light.direction);
            cosConeAngle = 1.0f;
        }
        return;
    }

    aabbMin = float3(0.0f);
    aabbMax = float3(0.0f);
    center = float3(0.0f);
}

LightBVHBuild BuildLightBVH(Span<GSLight const> lights, Span<GSEmissiveCluster const> clusters,
                            LightBVHOptions const& options, Allocator* alloc)
{
    CHECK(alloc);
    LightBVHBuild bvh(alloc);
    bvh.lightBitmasks.assign(lights.size() + clusters.size(), std::numeric_limits<uint64_t>::max());

    CHECK_MSG(options.binCount > 1u, "binCount must be > 1");

    BuildingData data(bvh.nodes, alloc);
    data.lightsData.reserve(lights.size() + clusters.size());
    data.lightIndices.reserve(lights.size() + clusters.size());
    data.lightBitmasks = bvh.lightBitmasks;
    Vector<LightBVHNode> distantNodes(alloc);
    BuildingData distantData(distantNodes, alloc);
    distantData.lightsData.reserve(lights.size());
    distantData.lightIndices.reserve(lights.size());
    distantData.lightBitmasks = bvh.lightBitmasks;
    bool hasSky = false;

    for (uint32_t i = 0; i < lights.size(); ++i)
    {
        GSLight const& light = lights[i];
        uint32_t type = GSLightTypeCPU(light);
        float proposalWeight = ComputeLightProposalWeight(light);
        if (IsDistantLightType(type))
        {
            if (proposalWeight > 0.0f)
            {
                LightSortData sort{};
                if (type == kGSLightTypeEnvironment)
                    ComputeEnvironmentLightBounds(sort.bounds.minPoint, sort.bounds.maxPoint, sort.center,
                                                  sort.coneDirection, sort.cosConeAngle);
                else
                    ComputeDirectionalLightBounds(light, sort.bounds.minPoint, sort.bounds.maxPoint, sort.center,
                                                  sort.coneDirection, sort.cosConeAngle);
                sort.flux = proposalWeight;
                sort.lightIndex = i;
                sort.entitySlot = i;
                distantData.lightsData.push_back(sort);
                if (type == kGSLightTypeEnvironment)
                {
                    hasSky = true;
                    if (distantData.lightsData.size() > 1)
                        std::swap(distantData.lightsData.front(), distantData.lightsData.back());
                }
            }
            continue;
        }
        if (!IsFiniteLightType(type) || proposalWeight <= 0.0f)
            continue;

        LightSortData sort{};
        ComputeAnalyticalLightBounds(light, sort.bounds.minPoint, sort.bounds.maxPoint, sort.center,
                                     sort.coneDirection, sort.cosConeAngle);
        sort.flux = proposalWeight;
        sort.lightIndex = i;
        sort.entitySlot = i;
        data.lightsData.push_back(sort);
    }
    uint32_t const analyticCount = static_cast<uint32_t>(data.lightsData.size());
    for (uint32_t i = 0; i < clusters.size(); ++i)
    {
        GSEmissiveCluster const& cluster = clusters[i];
        if (cluster.flux <= 0.0f)
            continue;
        LightSortData sort{};
        sort.bounds.minPoint = cluster.origin - cluster.extent;
        sort.bounds.maxPoint = cluster.origin + cluster.extent;
        sort.center = cluster.origin;
        sort.coneDirection = float3(0.0f);
        sort.cosConeAngle = kLightBVHInvalidCosConeAngle;
        sort.flux = cluster.flux;
        sort.lightIndex = kLightSelectionClusterBit | i;
        sort.entitySlot = static_cast<uint32_t>(lights.size()) + i;
        data.lightsData.push_back(sort);
    }

    SplitFn splitFn = getSplitFunction(options.splitHeuristic);
    if (!data.lightsData.empty())
    {
        CHECK_MSG(data.lightsData.size() <= kLightBVHMaxLightOffset + kLightBVHMaxLightsPerLeaf,
                  "Finite light count exceeds Light BVH encoding limits");
        data.nodes.reserve(2u * data.lightsData.size());
        // A mixed tree shares both subtrees with PT. Raster enters the analytic child directly.
        uint32_t const count = static_cast<uint32_t>(data.lightsData.size());
        bool const mixed = analyticCount > 0 && analyticCount < count;
        if (analyticCount) bvh.analyticRootNode = mixed ? 1u : 0u;
        buildInternal(options, splitFn, 0ull, 0u, Range{0u, count}, data, mixed ? analyticCount : 0u);

        float unusedCos = kLightBVHInvalidCosConeAngle;
        computeLightingConesInternal(0u, data, unusedCos);

        bvh.lightIndices = std::move(data.lightIndices);
        bvh.lightBitmasks = std::move(data.lightBitmasks);
        bvh.valid = true;
        finalizeNodeIndices(bvh);
    }

    bvh.analyticLightIndexCount = analyticCount;
    bvh.finiteLightIndexCount = static_cast<uint32_t>(bvh.lightIndices.size());
    if (!distantData.lightsData.empty())
    {
        distantNodes.reserve(2u * distantData.lightsData.size());
        // Isolate the full-sphere sky so the directional subtree keeps its cone, even for a dim HDRI.
        // In preorder a mixed root is followed by the sky leaf and then the directional root.
        uint32_t const count = static_cast<uint32_t>(distantData.lightsData.size());
        buildInternal(options, splitFn, 0ull, 0u, Range{0u, count}, distantData, hasSky && count > 1 ? 1u : 0u);
        float unusedCos = kLightBVHInvalidCosConeAngle;
        computeLightingConesInternal(0u, distantData, unusedCos);

        uint32_t nodeBase = static_cast<uint32_t>(bvh.nodes.size());
        uint32_t lightBase = static_cast<uint32_t>(bvh.lightIndices.size());
        bvh.distantRootNode = nodeBase;
        bvh.distantNodeCount = static_cast<uint32_t>(distantNodes.size());
        for (LightBVHNode& node : distantNodes)
        {
            if (LightBVHNodeIsLeaf(node))
                LightBVHNodeSetLeaf(node, LightBVHNodeLightCount(node),
                                    lightBase + LightBVHNodeLightOffset(node));
            else
                LightBVHNodeSetInternal(node, nodeBase + LightBVHNodeRightChild(node));
            bvh.nodes.push_back(node);
        }
        bvh.lightIndices.insert(bvh.lightIndices.end(), distantData.lightIndices.begin(),
                                distantData.lightIndices.end());
        for (LightSortData const& light : distantData.lightsData)
            bvh.lightBitmasks[light.entitySlot] = distantData.lightBitmasks[light.entitySlot];
    }
    bvh.stats.byteSize = static_cast<uint32_t>(bvh.nodes.size() * sizeof(GSLightBVHNode));
    bvh.stats.globalLightCount = static_cast<uint32_t>(distantData.lightsData.size());
    bvh.gpuNodes.reserve(bvh.nodes.size());
    for (LightBVHNode const& node : bvh.nodes)
        bvh.gpuNodes.push_back(PackLightBVHNode(node));
    return bvh;
}

bool ValidateLightBVH(LightBVHBuild const& bvh, Span<GSLight const> lights,
                      Span<GSEmissiveCluster const> clusters, String* outError)
{
    auto Fail = [&](char const* message)
    {
        if (outError)
            *outError = message;
        return false;
    };

    if (bvh.lightBitmasks.size() != lights.size() + clusters.size())
        return Fail("lightBitmasks size mismatch");

    uint32_t expectedDistant = 0;
    uint32_t expectedFinite = 0;
    for (GSLight const& light : lights)
    {
        uint32_t type = GSLightTypeCPU(light);
        float proposalWeight = ComputeLightProposalWeight(light);
        if (IsDistantLightType(type) && proposalWeight > 0.0f)
            ++expectedDistant;
        else if (IsFiniteLightType(type) && proposalWeight > 0.0f)
            ++expectedFinite;
    }
    uint32_t const expectedAnalytic = expectedFinite;
    for (GSEmissiveCluster const& cluster : clusters)
        if (cluster.flux > 0.0f)
            ++expectedFinite;

    if (!bvh.globalLightIndices.empty())
        return Fail("global light list should be empty");
    if (bvh.valid != (expectedFinite != 0))
        return Fail("finite BVH validity mismatch");
    if ((bvh.distantRootNode != UINT32_MAX) != (expectedDistant != 0))
        return Fail("distant BVH validity mismatch");
    if ((bvh.valid || expectedDistant != 0) && bvh.nodes.empty())
        return Fail("valid BVH has no nodes");
    bool const mixed = expectedAnalytic > 0 && expectedFinite > expectedAnalytic;
    if ((expectedAnalytic == 0 && bvh.analyticRootNode != UINT32_MAX) ||
        (expectedAnalytic > 0 && bvh.analyticRootNode != (mixed ? 1u : 0u)))
        return Fail("incorrect analytic subtree root");
    if (mixed && LightBVHNodeIsLeaf(bvh.nodes[0]))
        return Fail("mixed finite root has no children");
    uint32_t const firstClusterNode = mixed ? LightBVHNodeRightChild(bvh.nodes[0]) :
                                      (expectedAnalytic == 0 ? 0u : UINT32_MAX);
    if (bvh.analyticLightIndexCount != expectedAnalytic || bvh.finiteLightIndexCount != expectedFinite ||
        bvh.lightIndices.size() != static_cast<size_t>(expectedFinite + expectedDistant))
        return Fail("BVH light membership mismatch");
    if (bvh.gpuNodes.size() != bvh.nodes.size())
        return Fail("packed node count mismatch");
    for (size_t i = 0; i < bvh.nodes.size(); ++i)
    {
        LightBVHNode const& source = bvh.nodes[i];
        LightBVHNode packed = UnpackLightBVHNode(bvh.gpuNodes[i]);
        if (packed.header != source.header || packed.flux != source.flux)
            return Fail("packed node metadata mismatch");
        float3 sourceMin, sourceMax, packedMin, packedMax;
        LightBVHNodeGetAABB(source, sourceMin, sourceMax);
        LightBVHNodeGetAABB(packed, packedMin, packedMax);
        if (any(greaterThan(packedMin, sourceMin)) || any(lessThan(packedMax, sourceMax)))
            return Fail("packed node bounds are not conservative");
        if (source.cosConeAngle > kLightBVHInvalidCosConeAngle &&
            packed.cosConeAngle > source.cosConeAngle + 1e-5f)
            return Fail("packed node cone is not conservative");
    }

    Vector<uint8_t> covered(lights.size() + clusters.size(), 0u, bvh.allocator);
    Stack<Pair<uint32_t, uint32_t>> stack{Deque<Pair<uint32_t, uint32_t>>(bvh.allocator)};
    if (bvh.valid)
        stack.push({0u, 0u});
    while (!stack.empty())
    {
        auto [nodeIndex, depth] = stack.top();
        stack.pop();
        if (nodeIndex >= bvh.nodes.size() || depth > kLightBVHMaxDepth)
            return Fail("node index/depth out of range");

        LightBVHNode const& node = bvh.nodes[nodeIndex];
        float3 aabbMin, aabbMax;
        LightBVHNodeGetAABB(node, aabbMin, aabbMax);
        if (!all(lessThanEqual(aabbMin, aabbMax)))
            return Fail("invalid node AABB");
        if (!(node.flux >= 0.0f))
            return Fail("negative node flux");

        if (LightBVHNodeIsLeaf(node))
        {
            uint32_t count = LightBVHNodeLightCount(node);
            uint32_t offset = LightBVHNodeLightOffset(node);
            if (count != 1u || offset + count > bvh.lightIndices.size())
                return Fail("leaf light range out of bounds");

            AABB leafBounds;
            float leafFlux = 0.0f;
            for (uint32_t i = 0; i < count; ++i)
            {
                uint32_t lightIndex = bvh.lightIndices[offset + i];
                bool isCluster = (lightIndex & kLightSelectionClusterBit) != 0u;
                if (isCluster != (nodeIndex >= firstClusterNode))
                    return Fail("finite light is in the wrong subtree");
                uint32_t index = lightIndex & kLightSelectionIndexMask;
                uint32_t entitySlot = isCluster ? static_cast<uint32_t>(lights.size()) + index : index;
                if ((!isCluster && (index >= lights.size() || !IsFiniteLightType(GSLightTypeCPU(lights[index])))) ||
                    (isCluster && index >= clusters.size()))
                    return Fail("leaf contains invalid finite entity");
                if (covered[entitySlot])
                    return Fail("duplicate finite light in leaves");
                covered[entitySlot] = 1u;

                float3 childMin, childMax, center, coneDirection;
                float cosConeAngle = kLightBVHInvalidCosConeAngle;
                if (isCluster)
                {
                    childMin = clusters[index].origin - clusters[index].extent;
                    childMax = clusters[index].origin + clusters[index].extent;
                }
                else
                    ComputeAnalyticalLightBounds(lights[index], childMin, childMax, center, coneDirection,
                                                 cosConeAngle);
                leafBounds |= AABB{childMin, childMax};
                leafFlux += isCluster ? clusters[index].flux : ComputeLightProposalWeight(lights[index]);

                uint32_t replay = 0u;
                uint64_t bits = bvh.lightBitmasks[entitySlot];
                for (uint32_t d = 0; d < depth; ++d)
                {
                    if (LightBVHNodeIsLeaf(bvh.nodes[replay]))
                        return Fail("path mask reached leaf early");
                    bool goRight = (bits & 1ull) != 0ull;
                    replay = goRight ? LightBVHNodeRightChild(bvh.nodes[replay]) : replay + 1u;
                    bits >>= 1;
                }
                if (replay != nodeIndex)
                    return Fail("path mask does not replay to leaf");
            }
            if (any(lessThan(leafBounds.minPoint, aabbMin - float3(1e-3f))) ||
                any(greaterThan(leafBounds.maxPoint, aabbMax + float3(1e-3f))))
                return Fail("leaf AABB does not cover children");
            float fluxTolerance = 1e-4f * std::max(1.0f, leafFlux);
            if (std::abs(leafFlux - node.flux) > fluxTolerance)
                return Fail("leaf flux mismatch");
        }
        else
        {
            uint32_t left = nodeIndex + 1u;
            uint32_t right = LightBVHNodeRightChild(node);
            if (left >= bvh.nodes.size() || right >= bvh.nodes.size() || right <= left)
                return Fail("invalid internal child indices");
            stack.push({left, depth + 1u});
            stack.push({right, depth + 1u});
        }
    }

    for (uint32_t i = 0; i < lights.size(); ++i)
    {
        if (IsFiniteLightType(GSLightTypeCPU(lights[i])) && ComputeLightProposalWeight(lights[i]) > 0.0f &&
            !covered[i])
            return Fail("finite light missing from BVH");
    }
    for (uint32_t i = 0; i < clusters.size(); ++i)
    {
        if (clusters[i].flux > 0.0f && !covered[lights.size() + i])
            return Fail("emissive cluster missing from BVH");
    }

    if (expectedDistant != 0)
    {
        if (bvh.distantNodeCount != 2u * expectedDistant - 1u ||
            bvh.distantRootNode + bvh.distantNodeCount != bvh.nodes.size())
            return Fail("invalid distant tree size");
        stack.push({bvh.distantRootNode, 0u});
        while (!stack.empty())
        {
            auto [nodeIndex, depth] = stack.top();
            stack.pop();
            if (nodeIndex >= bvh.nodes.size() || depth > kLightBVHMaxDepth)
                return Fail("distant node index/depth out of range");

            LightBVHNode const& node = bvh.nodes[nodeIndex];
            if (LightBVHNodeIsLeaf(node))
            {
                uint32_t count = LightBVHNodeLightCount(node);
                uint32_t offset = LightBVHNodeLightOffset(node);
                if (count != 1u || offset < bvh.finiteLightIndexCount ||
                    offset + count > bvh.lightIndices.size())
                    return Fail("distant leaf light range out of bounds");
                for (uint32_t i = 0; i < count; ++i)
                {
                    uint32_t lightIndex = bvh.lightIndices[offset + i];
                    if (lightIndex >= lights.size() ||
                        !IsDistantLightType(GSLightTypeCPU(lights[lightIndex])) || covered[lightIndex])
                        return Fail("invalid or duplicate distant light");
                    if (GSLightTypeCPU(lights[lightIndex]) == kGSLightTypeEnvironment && expectedDistant > 1 &&
                        (nodeIndex != bvh.distantRootNode + 1 || depth != 1 || count != 1 ||
                         LightBVHNodeRightChild(bvh.nodes[bvh.distantRootNode]) != bvh.distantRootNode + 2))
                        return Fail("sky must be the first child of the distant root");
                    covered[lightIndex] = 1u;

                    uint32_t replay = bvh.distantRootNode;
                    uint64_t bits = bvh.lightBitmasks[lightIndex];
                    for (uint32_t d = 0; d < depth; ++d)
                    {
                        bool goRight = (bits & 1ull) != 0ull;
                        replay = goRight ? LightBVHNodeRightChild(bvh.nodes[replay]) : replay + 1u;
                        bits >>= 1;
                    }
                    if (replay != nodeIndex)
                        return Fail("distant path mask does not replay to leaf");
                }
            }
            else
            {
                uint32_t left = nodeIndex + 1u;
                uint32_t right = LightBVHNodeRightChild(node);
                if (left >= bvh.nodes.size() || right >= bvh.nodes.size() || right <= left)
                    return Fail("invalid distant child indices");
                stack.push({left, depth + 1u});
                stack.push({right, depth + 1u});
            }
        }
        for (uint32_t i = 0; i < lights.size(); ++i)
        {
            if (IsDistantLightType(GSLightTypeCPU(lights[i])) &&
                ComputeLightProposalWeight(lights[i]) > 0.0f && !covered[i])
                return Fail("distant light missing from BVH");
        }
    }
    return true;
}

bool LightBVHRunBuilderSelfTests(Allocator* alloc, String* outError)
{
    Array<GSLight, 2> lights{};
    lights[0].flags = kGSLightTypeEnvironment;
    lights[1].flags = kGSLightTypePoint;
    lights[1].color = float3(1.0f);
    lights[1].power = 1.0f;
    lights[1].position = float3(2.0f, 1.0f, 0.0f);
    lights[1].params.x = 0.1f;

    Array<GSEmissiveCluster, 2> clusters{};
    clusters[0].flux = 2.0f;
    clusters[0].origin = float3(-2.0f, 0.0f, 0.0f);
    clusters[0].extent = float3(0.5f);
    clusters[1].flux = 3.0f;
    clusters[1].origin = float3(0.0f, 2.0f, 0.0f);
    clusters[1].extent = float3(0.25f);

    LightBVHBuild bvh = BuildLightBVH(lights, clusters, LightBVHOptions{}, alloc);
    return ValidateLightBVH(bvh, lights, clusters, outError);
}
