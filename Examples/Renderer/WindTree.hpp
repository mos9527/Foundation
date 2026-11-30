#pragma once

#include <Renderer/GPUScene.hpp>
#include <algorithm>
#include <cmath>
#include <random>

namespace WindTree
{
    // Each limb is a tapered tube. A child starts on a ring of its parent, so
    // sampling one wind field at the ring centers keeps every fork connected.
    constexpr uint32_t kSpans = 9;
    constexpr uint32_t kSides = 8;
    constexpr float kGoldenAngle = 2.3999632f;
    constexpr float3 kUp{0, 1, 0};

    struct Ring
    {
        float3 center;
        float radius;
    };

    struct Shoot
    {
        uint32_t limb, ring;
        quat localRotation;
        GSInstance instance;
    };

    struct Tree
    {
        Vector<Array<Ring, kSpans + 1>> limbs{GLOBAL_ALLOC};
        Vector<Shoot> shoots{GLOBAL_ALLOC};
        Vector<FQVertex> bark{GLOBAL_ALLOC};
        Vector<uint32_t> indices{GLOBAL_ALLOC};

        Tree()
        {
            std::minstd_rand rng{4711};
            Grow(rng, 0, float3(0), kUp, 4.25f, 0.18f);
            bark.resize(limbs.size() * (kSpans + 1) * kSides);
            for (uint32_t limb = 0; limb < limbs.size(); ++limb)
            {
                for (uint32_t ring = 0; ring < kSpans; ++ring)
                {
                    uint32_t first = (limb * (kSpans + 1) + ring) * kSides;
                    for (uint32_t side = 0; side < kSides; ++side)
                    {
                        uint32_t a = first + side, b = first + (side + 1) % kSides;
                        indices.insert(indices.end(), {a, a + kSides, b, b, a + kSides, b + kSides});
                    }
                }
            }
        }

        void Pose(float time, float strength)
        {
            Array<float3, kSides> radial;
            for (uint32_t side = 0; side < kSides; ++side)
            {
                float angle = two_pi<float>() * side / kSides;
                radial[side] = float3(std::cos(angle), 0, std::sin(angle));
            }
            size_t nextShoot = 0;
            for (uint32_t limb = 0; limb < limbs.size(); ++limb)
            {
                auto const& rings = limbs[limb];
                Array<float3, kSpans + 1> centers;
                for (uint32_t i = 0; i <= kSpans; ++i)
                {
                    float3 p = rings[i].center;
                    float phase = 2.7f * time - 0.8f * p.x - 0.55f * p.y;
                    float gust = std::sin(phase) + 0.35f * std::sin(1.9f * phase + p.z);
                    centers[i] = p +
                        strength * p.y * p.y * 0.036f *
                            float3(gust, -0.08f * gust * gust, 0.24f * std::sin(phase + p.z));
                }
                for (uint32_t i = 0; i <= kSpans; ++i)
                {
                    uint32_t lo = i ? i - 1 : 0, hi = std::min(i + 1, kSpans);
                    float3 span = centers[hi] - centers[lo];
                    float spanLength = length(span);
                    float3 axis = limb == 0 && i == 0 ? kUp : span / spanLength;
                    float taper = (rings[lo].radius - rings[hi].radius) / spanLength;
                    quat frame(kUp, axis);
                    for (uint32_t side = 0; side < kSides; ++side)
                    {
                        float3 outward = frame * radial[side];
                        bark[(limb * (kSpans + 1) + i) * kSides + side] =
                            FQVertex::Pack({.position = centers[i] + outward * rings[i].radius,
                                            .normal = normalize(outward + taper * axis),
                                            .tangent = cross(outward, axis),
                                            .bitangentSign = -1.0f,
                                            .uv = {float(side) / kSides, float(i) / kSpans}});
                    }
                    // Shoots are generated in limb/ring order. Their bases and rotations
                    // follow the very same frames that place the bark vertices.
                    while (nextShoot < shoots.size() && shoots[nextShoot].limb == limb && shoots[nextShoot].ring == i)
                    {
                        auto& shoot = shoots[nextShoot++];
                        shoot.instance.transform = centers[i];
                        shoot.instance.rotation = frame * shoot.localRotation;
                    }
                }
            }
        }

    private:
        void Grow(std::minstd_rand& rng, uint32_t depth, float3 base, float3 axis, float length, float radius)
        {
            auto random = [&] { return std::generate_canonical<float, 24>(rng); };
            uint32_t limb = static_cast<uint32_t>(limbs.size());
            Array<Ring, kSpans + 1> rings;
            float azimuth = two_pi<float>() * random();
            float3 sweep{std::cos(azimuth), 0, std::sin(azimuth)};
            float3 center = base;
            for (uint32_t i = 0; i <= kSpans; ++i)
            {
                float u = float(i) / kSpans;
                rings[i] = {center, radius * (1.0f - 0.96f * u)};
                center += normalize(axis + u * (0.38f * sweep + 0.48f * kUp)) * (length / kSpans);
            }
            if (depth == 0)
                rings[0].radius *= 1.65f;
            limbs.push_back(rings);

            // Mature wood carries lateral limbs. Fine twigs carry alternating sprays of leaves.
            for (uint32_t i = 1; i <= kSpans; ++i)
            {
                if ((depth == 3 && (i % 2 == 0 || i == kSpans)) || (depth == 2 && i == kSpans))
                {
                    float roll = azimuth + i * kGoldenAngle;
                    quat orientation = angleAxis(roll, kUp) * angleAxis(0.55f + 0.65f * random(), float3(0, 0, 1)) *
                        angleAxis(2.0f * random() - 1.0f, kUp);
                    shoots.push_back({limb, i, orientation,
                                      GSInstance{.scale = float3(0.78f + 0.48f * random()),
                                                 .materialIndex = 2u + static_cast<uint32_t>(rng() % 3u)}});
                }
            }
            if (depth == 3)
                return;
            uint32_t first = depth == 2 ? 4u : 3u;
            uint32_t stride = depth == 0 ? 1u : 2u;
            for (uint32_t i = first; i <= kSpans; i += stride)
            {
                float u = float(i) / kSpans;
                float angle = azimuth + kGoldenAngle * ((i - first) / stride) + 0.4f * random();
                float3 lateral{std::cos(angle), 0, std::sin(angle)};
                float3 tangent = normalize(rings[i].center - rings[i - 1].center);
                float3 direction =
                    normalize(quat(kUp, tangent) * lateral + (0.4f + 0.6f * random()) * tangent + 0.18f * kUp);
                float childLength = length * (0.74f - 0.32f * u) * (0.88f + 0.24f * random());
                Grow(rng, depth + 1, rings[i].center, direction, childLength, radius * (0.54f - 0.24f * u));
            }
        }
    };
} // namespace WindTree
