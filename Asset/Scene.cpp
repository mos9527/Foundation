#include "Scene.hpp"
#include <glm/gtx/quaternion.hpp>

namespace Asset
{
    mat4 Transform::Matrix() const
    {
        return glm::translate(mat4(1), position) * glm::mat4_cast(rotation) * glm::scale(mat4(1), scale);
    }
    Transform Transform::FromMatrix(mat4 const& value)
    {
        // Factor the affine basis without an absolute determinant cutoff. A unit
        // conversion in a parent can make three independent world axes very small.
        const glm::dmat3 basis(value);
        const glm::dvec3 zero(0);
        auto x = basis[0];
        if (x == zero)
            x = cross(basis[1], basis[2]);
        auto z = cross(x, basis[1]);
        if (z == zero)
            z = cross(x, cross(basis[2], x));

        Transform t{.position = float3(value[3]), .scale = float3(0)};
        if (z == zero)
        {
            // A collapsed TRS has at most one surviving axis here.
            for (int i = 0; i < 3; ++i)
                if (basis[i] != zero)
                {
                    auto magnitude = length(basis[i]);
                    t.scale[i] = float(magnitude);
                    t.rotation = glm::rotation(glm::dmat3(1)[i], basis[i] / magnitude);
                    break;
                }
            return t;
        }

        // Orthogonalize in X, Y, Z order. Reflections retain the existing
        // convention of putting a negative sign on all three scales.
        x = normalize(x);
        z = normalize(z);
        if (dot(z, basis[2]) < 0)
            x = -x;
        auto y = cross(z, x);
        t.scale = {float(dot(x, basis[0])), float(dot(y, basis[1])), float(dot(z, basis[2]))};
        t.rotation = normalize(quat_cast(glm::dmat3(x, y, z)));
        return t;
    }
    Transform Node::AtOrigin(Transform transform, float3 parentOrigin) const
    {
        transform.position += transform.rotation * (transform.scale * origin) - parentOrigin;
        return transform;
    }
    Transform Node::FromOrigin(Transform transform, float3 parentOrigin) const
    {
        transform.position += parentOrigin - transform.rotation * (transform.scale * origin);
        return transform;
    }
    void Node::SetRestAtOrigin(Transform transform, float3 parentOrigin)
    {
        rest = FromOrigin(transform, parentOrigin);
    }
    void Node::AlignPose(Transform const& local)
    {
        auto shift = local.position - pose.position;
        // Apply the same edit to sampled poses so playback retains the camera's motion.
        rest.position += shift;
        animationTranslationOffset += shift;
        if (local.rotation == pose.rotation)
            return;
        auto turn = normalize(local.rotation * inverse(pose.rotation));
        rest.rotation = normalize(turn * rest.rotation);
        animationRotationOffset = normalize(turn * animationRotationOffset);
    }
    float SceneLight::EffectivePower() const
    {
        return float(std::min(double(sampledPower >= 0 ? sampledPower : light.power) * intensityScale,
                              double(std::numeric_limits<float>::max())));
    }
    void SceneLight::SetType(uint32_t type)
    {
        auto previous = light.flags & kGSLightTypeMask;
        light.flags = (light.flags & ~kGSLightTypeMask) | type;
        if (type == kGSLightTypeDisk || type == kGSLightTypeRect)
        {
            if (previous != kGSLightTypeDisk && previous != kGSLightTypeRect)
                light.params = {1, 1, 0, 0};
        }
        else
            light.params = {type == kGSLightTypeDirectional ? radians(2.f) : .05f, 1, std::cos(radians(45.f)), 0};
    }
} // namespace Asset
