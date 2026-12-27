#pragma once

// Cell tests and exact shading both trace toward the gather position.
// Trim only the endpoints so thin blockers close to either end still count.
bool ProbeVisibilitySegment(float3 origin, float3 target, out RayDesc ray)
{
    const float epsilon = 1e-6f;
    float3 delta = target - origin;
    float dist = length(delta);
    ray = {};
    if (dist <= 2 * epsilon) return false;
    ray.Origin = origin;
    ray.Direction = delta / dist;
    ray.TMin = epsilon;
    ray.TMax = dist - epsilon;
    return true;
}
