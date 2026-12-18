#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include "Math.hpp"
namespace Foundation::Math
{
    // RGB9E5 stores three unsigned mantissas with a shared scale of 2^(E-24).
    inline uint32_t quantizeRGB9E5(float3 rgb)
    {
        rgb = clamp(rgb, 0.f, 65408.f);
        const float peak = std::max({rgb.x, rgb.y, rgb.z});
        int e;
        (void)std::frexp(peak, &e);
        int exponent = peak > 0 ? std::max(0, e + 15) : 0;
        float scale = std::ldexp(1.f, 24 - exponent);
        if (peak * scale >= 511.5f)
        {
            ++exponent;
            scale *= .5f;
        }
        auto q = [scale](float v) { return uint32_t(v * scale + .5f); };
        return q(rgb.x) | (q(rgb.y) << 9) | (q(rgb.z) << 18) | (uint32_t(exponent) << 27);
    }

    inline float3 dequantizeRGB9E5(uint32_t packed)
    {
        float scale = std::ldexp(1.f, int(packed >> 27) - 24);
        return float3(float(packed & 0x1ffu), float((packed >> 9) & 0x1ffu), float((packed >> 18) & 0x1ffu)) * scale;
    }

    /**
     * Quantize a float into a floating point value with a limited number of significant mantissa bits, preserving the
     * IEEE-754 fp32 binary representation Generates +-inf for overflow, preserves NaN, flushes denormals to zero,
     * rounds to nearest Assumes N is in a valid mantissa precision range, which is 1..23
     */
    float quantizeFP32(float v, int32_t N);

    /**
     * Quantize a float into half-precision (as defined by IEEE-754 fp16) floating point value
     * Generates +-inf for overflow, preserves NaN, flushes denormals to zero, rounds to nearest
     * Representable magnitude range: [6e-5; 65504]
     * Maximum relative reconstruction error: 5e-4
     */
    uint16_t quantizeFP16(float v);

    /**
     * Reverse quantization of a half-precision (as defined by IEEE-754 fp16) floating point value
     * Preserves Inf/NaN, flushes denormals to zero
     */
    float dequantizeFP16(uint16_t h);

    /* [0,1] range -> [0, 1 << NBits) \in N */
    inline uint32_t quantizeUnorm(float v, int32_t N)
    {
        const auto scale = static_cast<float>((1 << N) - 1);

        v = (v >= 0) ? v : 0;
        v = (v <= 1) ? v : 1;

        return static_cast<int>(v * scale + 0.5f);
    }

    /* [0, 1 << NBits) \in N -> [0, 1] range */
    inline float dequantizeUnorm(int32_t q, int32_t Nbits) { return q / static_cast<float>((1 << Nbits) - 1); }

    /**
     * [-1, 1] range -> [-(1<< (Nbits - 1)) - 1, (1 << (Nbits - 1))] \in N
     * e.g. Nbits = 10 -> [-511, 512]
     * In transport you may want to add 1 << (Nbits - 1) to the quantized value to shift it to [0, 1 << NBits) range
     * since you'd be packing complement int32 bits - truncation would result in a loss of precision
     * To do this, use QuantizeSnormShifted and DequantizeSnormShifted
     */
    inline int32_t quantizeSnorm(float v, int32_t N)
    {
        const auto scale = static_cast<float>((1 << (N - 1)) - 1);

        float round = (v >= 0 ? 0.5f : -0.5f);

        v = (v >= -1) ? v : -1;
        v = (v <= +1) ? v : +1;

        return static_cast<int>(v * scale + round);
    }

    // [-(1<< (Nbits - 1)) - 1, (1 << (Nbits - 1))] \in N -> [-1, 1]
    inline float dequantizeSnorm(int32_t q, int32_t Nbits) { return q / static_cast<float>((1 << (Nbits - 1)) - 1); }

    // [-1, 1] range -> [0, 1 << NBits) \in N
    inline uint32_t quantizeSnormShifted(float v, int32_t Nbits)
    {
        return quantizeSnorm(v, Nbits) + (1 << (Nbits - 1));
    }

    // [0, 1 << NBits) \in N -> [-1, 1] range
    inline float dequantizeSnormShifted(uint32_t q, int32_t Nbits)
    {
        return dequantizeSnorm(q - (1 << (Nbits - 1)), Nbits);
    }
} // namespace Foundation::Math
