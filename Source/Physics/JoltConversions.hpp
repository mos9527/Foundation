#pragma once
#include "JoltPhysicsWorld.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <cmath>

namespace Foundation::Physics::Detail
{
    inline JPH::Vec3 ToJolt(float3 const& v) { return JPH::Vec3(v.x, v.y, v.z); }
    inline JPH::RVec3 ToJoltR(float3 const& v) { return JPH::RVec3(v.x, v.y, v.z); }
    inline JPH::Quat ToJolt(quat const& q) { return JPH::Quat(q.x, q.y, q.z, q.w); }
    inline float3 FromJolt(JPH::Vec3Arg v) { return float3(v.GetX(), v.GetY(), v.GetZ()); }
    inline float3 FromJoltR(JPH::RVec3Arg v) { return float3(v.GetX(), v.GetY(), v.GetZ()); }
    inline quat FromJolt(JPH::QuatArg q) { return quat(q.GetX(), q.GetY(), q.GetZ(), q.GetW()); }

    inline JPH::EMotionType ToJolt(PhysicsMotionType motion)
    {
        switch (motion)
        {
        case PhysicsMotionType::Static:
            return JPH::EMotionType::Static;
        case PhysicsMotionType::Kinematic:
            return JPH::EMotionType::Kinematic;
        case PhysicsMotionType::Dynamic:
            return JPH::EMotionType::Dynamic;
        }
        return JPH::EMotionType::Dynamic;
    }

    inline bool Finite(float3 const& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

    inline bool ValidPose(PhysicsBodyPose const& pose)
    {
        return Finite(pose.position) && std::abs(dot(pose.rotation, pose.rotation) - 1.f) < 1.e-5f;
    }

    inline bool NonNegative(float v) { return v >= 0 && std::isfinite(v); }

    inline bool ValidProperties(PhysicsBodyProperties const& props)
    {
        auto i = props.inertia;
        return NonNegative(props.mass) && Finite(i) && (i == float3(0) || (i.x > 0 && i.y > 0 && i.z > 0)) &&
            NonNegative(props.friction) && NonNegative(props.restitution) && NonNegative(props.linearDamping) &&
            NonNegative(props.angularDamping) && std::isfinite(props.gravityFactor);
    }

    inline JPH::EMotionQuality MotionQuality(PhysicsBodyProperties const& props)
    {
        return props.continuous ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
    }

    inline JPH::MassProperties MassProperties(JPH::Shape const& shape, PhysicsBodyProperties const& props)
    {
        auto result = shape.GetMassProperties();
        if (props.mass > 0)
            result.ScaleToMass(props.mass);
        if (props.inertia != float3(0))
            result.mInertia = JPH::Mat44::sScale(ToJolt(props.inertia));
        return result;
    }
} // namespace Foundation::Physics::Detail
