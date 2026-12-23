#include "JoltConversions.hpp"

#include <Jolt/Physics/PhysicsSystem.h>

namespace Foundation::Physics
{
    using namespace Detail;

    PhysicsStatus JoltPhysicsWorld::SetAngularVelocity(PhysicsBodyHandle handle, float3 const& velocity)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (!Finite(velocity) || bodies.GetMotionType(id) == JPH::EMotionType::Static)
            return PhysicsStatus::InvalidArgument;
        bodies.SetAngularVelocity(id, ToJolt(velocity));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::GetAngularVelocity(PhysicsBodyHandle handle, float3& outVelocity) const
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        outVelocity = FromJolt(Impl().GetBodyInterface().GetAngularVelocity(id));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::GetBodyProperties(PhysicsBodyHandle handle, PhysicsBodyProperties& out) const
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        JPH::BodyLockRead lock(Impl().GetBodyLockInterface(), id);
        if (!lock.Succeeded())
            return PhysicsStatus::InvalidHandle;
        auto const& body = lock.GetBody();
        auto const& mp = *body.GetMotionPropertiesUnchecked();
        out.mass = 1.f / mp.GetInverseMassUnchecked();
        out.inertia = FromJolt(mp.GetLocalSpaceInverseInertiaUnchecked().GetDiagonal3().Reciprocal());
        out.friction = body.GetFriction();
        out.restitution = body.GetRestitution();
        out.linearDamping = mp.GetLinearDamping();
        out.angularDamping = mp.GetAngularDamping();
        out.gravityFactor = mp.GetGravityFactor();
        out.continuous = mp.GetMotionQuality() == JPH::EMotionQuality::LinearCast;
        out.allowSleeping = body.GetAllowSleeping();
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetBodyProperties(PhysicsBodyHandle handle, PhysicsBodyProperties const& props)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        if (!ValidProperties(props))
            return PhysicsStatus::InvalidArgument;
        {
            JPH::BodyLockWrite lock(Impl().GetBodyLockInterface(), id);
            if (!lock.Succeeded())
                return PhysicsStatus::InvalidHandle;
            auto& body = lock.GetBody();
            auto& mp = *body.GetMotionPropertiesUnchecked();
            mp.SetMassProperties(mp.GetAllowedDOFs(), MassProperties(*body.GetShape(), props));
            mp.SetLinearDamping(props.linearDamping);
            mp.SetAngularDamping(props.angularDamping);
            mp.SetGravityFactor(props.gravityFactor);
            body.SetFriction(props.friction);
            body.SetRestitution(props.restitution);
            body.SetAllowSleeping(props.allowSleeping);
        }
        auto& bodies = Impl().GetBodyInterface();
        bodies.SetMotionQuality(id, MotionQuality(props));
        bodies.ActivateBody(id);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetMotionType(PhysicsBodyHandle handle, PhysicsMotionType motion)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        if (motion > PhysicsMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        auto& bodies = Impl().GetBodyInterface();
        bodies.SetMotionType(id, ToJolt(motion), JPH::EActivation::Activate);
        bodies.SetObjectLayer(id, motion == PhysicsMotionType::Static ? kPhysicsLayerNonMoving : kPhysicsLayerMoving);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::GetMotionType(PhysicsBodyHandle handle, PhysicsMotionType& outMotion) const
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        switch (Impl().GetBodyInterface().GetMotionType(id))
        {
        case JPH::EMotionType::Static:
            outMotion = PhysicsMotionType::Static;
            break;
        case JPH::EMotionType::Kinematic:
            outMotion = PhysicsMotionType::Kinematic;
            break;
        case JPH::EMotionType::Dynamic:
            outMotion = PhysicsMotionType::Dynamic;
            break;
        }
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::MoveKinematic(PhysicsBodyHandle handle, PhysicsBodyPose const& target, float dt)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (bodies.GetMotionType(id) != JPH::EMotionType::Kinematic || !ValidPose(target) ||
            !(dt > 0 && std::isfinite(dt)))
            return PhysicsStatus::InvalidArgument;
        bodies.MoveKinematic(id, ToJoltR(target.position), ToJolt(target.rotation), dt);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetBodyActive(PhysicsBodyHandle handle, bool active)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (bodies.GetMotionType(id) == JPH::EMotionType::Static)
            return PhysicsStatus::InvalidArgument;
        if (active)
            bodies.ActivateBody(id);
        else
            bodies.DeactivateBody(id);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::IsBodyActive(PhysicsBodyHandle handle, bool& outActive) const
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        outActive = Impl().GetBodyInterface().IsActive(id);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::AddTorque(PhysicsBodyHandle handle, float3 const& value)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (!Finite(value) || bodies.GetMotionType(id) != JPH::EMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        bodies.AddTorque(id, ToJolt(value));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::AddAngularImpulse(PhysicsBodyHandle handle, float3 const& value)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (!Finite(value) || bodies.GetMotionType(id) != JPH::EMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        bodies.AddAngularImpulse(id, ToJolt(value));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::AddForce(PhysicsBodyHandle handle, float3 const& value, float3 const& worldPoint)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (!Finite(value) || !Finite(worldPoint) || bodies.GetMotionType(id) != JPH::EMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        bodies.AddForce(id, ToJolt(value), ToJoltR(worldPoint));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::AddImpulse(PhysicsBodyHandle handle, float3 const& value, float3 const& worldPoint)
    {
        auto id = GetBodyID(handle);
        if (id.IsInvalid())
            return PhysicsStatus::InvalidHandle;
        auto& bodies = Impl().GetBodyInterface();
        if (!Finite(value) || !Finite(worldPoint) || bodies.GetMotionType(id) != JPH::EMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        bodies.AddImpulse(id, ToJolt(value), ToJoltR(worldPoint));
        return PhysicsStatus::Ok;
    }
} // namespace Foundation::Physics
