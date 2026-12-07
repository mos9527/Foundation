#include "Scene.hpp"
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/quaternion.hpp>

namespace Asset
{
    mat4 Transform::Matrix() const
    {
        return glm::translate(mat4(1), position) * glm::mat4_cast(rotation) * glm::scale(mat4(1), scale);
    }
    Transform Transform::FromMatrix(mat4 const& value)
    {
        Transform t;
        float3 skew;
        float4 perspective;
        glm::decompose(value, t.scale, t.rotation, t.position, skew, perspective);
        t.rotation = normalize(t.rotation);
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
        auto turn = normalize(local.rotation * inverse(pose.rotation));
        rest.position += shift;
        rest.rotation = normalize(turn * rest.rotation);
        // Apply the same edit to sampled poses so playback retains the camera's motion.
        animationTranslationOffset += shift;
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
