#include "JoltPhysicsWorld.hpp"
#include "JoltCommon.hpp"
#include "JoltConversions.hpp"

#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>
#include <mutex>

#include <Core/Container.hpp>
#include <Core/Logging.hpp>

JPH_SUPPRESS_WARNINGS

namespace Foundation::Physics
{
    using namespace Detail;
    namespace
    {
        namespace Layers
        {
            static constexpr JPH::ObjectLayer NON_MOVING = 0;
            static constexpr JPH::ObjectLayer MOVING = 1;
            static constexpr JPH::ObjectLayer NUM_LAYERS = 2;
        } // namespace Layers

        namespace BroadPhaseLayers
        {
            static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
            static constexpr JPH::BroadPhaseLayer MOVING(1);
            static constexpr JPH::uint NUM_LAYERS(2);
        } // namespace BroadPhaseLayers

        class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
        {
        public:
            bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
            {
                switch (inObject1)
                {
                case Layers::NON_MOVING:
                    return inObject2 == Layers::MOVING;
                case Layers::MOVING:
                    return true;
                default:
                    return false;
                }
            }
        };

        class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface
        {
        public:
            BPLayerInterfaceImpl()
            {
                mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
                mObjectToBroadPhase[Layers::MOVING] = BroadPhaseLayers::MOVING;
            }

            JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }
            JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
            {
                return mObjectToBroadPhase[inLayer];
            }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
            char const* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
            {
                switch ((JPH::BroadPhaseLayer::Type)inLayer)
                {
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::NON_MOVING:
                    return "NON_MOVING";
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::MOVING:
                    return "MOVING";
                default:
                    return "INVALID";
                }
            }
#endif
        private:
            JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
        };

        class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter
        {
        public:
            bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
            {
                switch (inLayer1)
                {
                case Layers::NON_MOVING:
                    return inLayer2 == BroadPhaseLayers::MOVING;
                case Layers::MOVING:
                    return true;
                default:
                    return false;
                }
            }
        };

        class QueryLayerFilter final : public JPH::ObjectLayerFilter
        {
        public:
            explicit QueryLayerFilter(uint32_t mask) : mMask(mask) {}
            bool ShouldCollide(JPH::ObjectLayer layer) const override
            {
                return layer < 32 && (mMask & (1u << layer)) != 0;
            }

        private:
            uint32_t mMask;
        };

        JPH::EActivation ToJolt(PhysicsActivation activation)
        {
            return activation == PhysicsActivation::Activate ? JPH::EActivation::Activate
                                                             : JPH::EActivation::DontActivate;
        }
    } // namespace

    struct JoltPhysicsWorld::State
    {
        struct ShapeSlot
        {
            uint32_t generation{1};
            uint32_t refCount{0};
            bool live{false};
            JPH::ShapeRefC shape;
        };

        struct BodySlot
        {
            uint32_t generation{1};
            bool live{false};
            PhysicsShapeHandle shape{};
            JPH::BodyID bodyId{};
        };

        struct ConstraintSlot
        {
            uint32_t generation{1};
            JPH::Ref<JPH::TwoBodyConstraint> constraint;
        };

        Core::Allocator* allocator{GLOBAL_ALLOC};
        JPH::TempAllocatorImpl tempAllocator;
        Core::UniquePtr<JPH::JobSystem> jobSystem;
        BPLayerInterfaceImpl broadPhaseLayerInterface;
        ObjectVsBroadPhaseLayerFilterImpl objectVsBroadPhaseLayerFilter;
        ObjectLayerPairFilterImpl objectLayerPairFilter;
        struct Contacts final : JPH::ContactListener, JPH::BodyFilter
        {
            struct Pair
            {
                PhysicsContact event;
                uint32_t count{};
            };
            Core::Map<Core::Pair<uint32_t, uint32_t>, Pair> active;
            std::mutex mutex;
            Core::Vector<PhysicsContact> pending;

            JoltPhysicsWorld const& world;
            Contacts(Core::Allocator* alloc, JoltPhysicsWorld const& owner) :
                active(alloc), pending(alloc), world(owner)
            {
            }

            bool ShouldCollide(JPH::BodyID const& id) const override { return world.GetBodyHandle(id).IsValid(); }

            void OnContactAdded(JPH::Body const& a, JPH::Body const& b, JPH::ContactManifold const& m,
                                JPH::ContactSettings&) override
            {
                auto first = world.GetBodyHandle(a.GetID());
                auto second = world.GetBodyHandle(b.GetID());
                if (!first.IsValid() || !second.IsValid())
                    return;
                std::lock_guard lock(mutex);
                auto& pair = active[{a.GetID().GetIndexAndSequenceNumber(), b.GetID().GetIndexAndSequenceNumber()}];
                if (pair.count++ == 0)
                {
                    pair.event = {first,
                                  second,
                                  FromJoltR(m.GetWorldSpaceContactPointOn1(0)),
                                  FromJolt(m.mWorldSpaceNormal),
                                  a.IsSensor() || b.IsSensor(),
                                  true};
                    pending.push_back(pair.event);
                }
            }
            void OnContactRemoved(JPH::SubShapeIDPair const& p) override
            {
                std::lock_guard lock(mutex);
                auto it = active.find(
                    {p.GetBody1ID().GetIndexAndSequenceNumber(), p.GetBody2ID().GetIndexAndSequenceNumber()});
                if (it != active.end() && --it->second.count == 0)
                {
                    it->second.event.entered = false;
                    pending.push_back(it->second.event);
                    active.erase(it);
                }
            }
        } contacts;
        JPH::PhysicsSystem physicsSystem;
        Core::Vector<ShapeSlot> shapes;
        Core::Vector<BodySlot> bodies;
        Core::Vector<uint32_t> freeShapes;
        Core::Vector<uint32_t> freeBodies;
        Core::Vector<PhysicsBodyHandle> handlesByID;
        Core::Vector<ConstraintSlot> constraints;
        Core::Vector<uint32_t> freeConstraints;

        State(JoltPhysicsWorld const& world, Core::JobSystem* jobs, PhysicsWorldDesc const& desc) :
            tempAllocator(desc.tempAllocatorBytes), contacts(allocator, world), shapes(allocator), bodies(allocator),
            freeShapes(allocator), freeBodies(allocator), handlesByID(allocator), constraints(allocator),
            freeConstraints(allocator)
        {
            if (jobs)
                jobSystem = Core::ConstructUniqueBase<JPH::JobSystem, FoundationJoltJobSystem>(
                    allocator, jobs, desc.maxJobs, desc.maxBarriers);
            else
                jobSystem =
                    Core::ConstructUniqueBase<JPH::JobSystem, JPH::JobSystemSingleThreaded>(allocator, desc.maxJobs);
            physicsSystem.Init(desc.maxBodies, desc.numBodyMutexes, desc.maxBodyPairs, desc.maxContactConstraints,
                               broadPhaseLayerInterface, objectVsBroadPhaseLayerFilter, objectLayerPairFilter);
            physicsSystem.SetGravity(ToJolt(desc.gravity));
            shapes.reserve(desc.maxBodies);
            bodies.reserve(desc.maxBodies);
            freeShapes.reserve(desc.maxBodies);
            freeBodies.reserve(desc.maxBodies);
            handlesByID.resize(desc.maxBodies);
        }

        [[nodiscard]] ShapeSlot* ResolveShape(PhysicsShapeHandle handle)
        {
            if (!handle.IsValid() || handle.index >= shapes.size())
                return nullptr;
            ShapeSlot& slot = shapes[handle.index];
            if (!slot.live || slot.generation != handle.generation)
                return nullptr;
            return &slot;
        }

        [[nodiscard]] ShapeSlot const* ResolveShape(PhysicsShapeHandle handle) const
        {
            return const_cast<State*>(this)->ResolveShape(handle);
        }

        [[nodiscard]] BodySlot* ResolveBody(PhysicsBodyHandle handle)
        {
            if (!handle.IsValid() || handle.index >= bodies.size())
                return nullptr;
            BodySlot& slot = bodies[handle.index];
            if (!slot.live || slot.generation != handle.generation)
                return nullptr;
            return &slot;
        }

        [[nodiscard]] BodySlot const* ResolveBody(PhysicsBodyHandle handle) const
        {
            return const_cast<State*>(this)->ResolveBody(handle);
        }

        void RemoveConstraint(uint32_t index)
        {
            auto& slot = constraints[index];
            physicsSystem.RemoveConstraint(slot.constraint);
            physicsSystem.GetBodyInterface().ActivateConstraint(slot.constraint);
            slot.constraint = nullptr;
            ++slot.generation;
            freeConstraints.push_back(index);
        }

        void DestroyBodySlot(BodySlot& slot)
        {
            JPH::BodyInterface& bodyInterface = physicsSystem.GetBodyInterface();
            handlesByID[slot.bodyId.GetIndex()] = {};
            bodyInterface.RemoveBody(slot.bodyId);
            bodyInterface.DestroyBody(slot.bodyId);
            if (ShapeSlot* shape = ResolveShape(slot.shape))
                --shape->refCount;
            slot.live = false;
            slot.bodyId = {};
            slot.shape = {};
            ++slot.generation;
        }
    };

    JoltPhysicsWorld::JoltPhysicsWorld(Core::JobSystem* jobs, PhysicsWorldDesc const& desc) : mDesc(desc)
    {
        CHECK(desc.maxBodies > 0);
        CHECK(desc.maxJobs > 0);
        CHECK(desc.maxBarriers > 0);
        CHECK(desc.tempAllocatorBytes > 0);

        // The type registry is process-wide. Sessions may overlap or be restarted independently.
        struct Types
        {
            Types()
            {
                JPH::RegisterDefaultAllocator();
                JPH::Factory::sInstance = new JPH::Factory();
                JPH::RegisterTypes();
            }
            ~Types()
            {
                JPH::UnregisterTypes();
                delete JPH::Factory::sInstance;
                JPH::Factory::sInstance = nullptr;
            }
        };
        static Types types;
        mImpl = new State(*this, jobs, desc);
    }

    JoltPhysicsWorld::~JoltPhysicsWorld()
    {
        if (!mImpl)
            return;

        for (auto& slot : mImpl->constraints)
            if (slot.constraint)
                Impl().RemoveConstraint(slot.constraint);
        mImpl->constraints.clear();

        for (State::BodySlot& slot : mImpl->bodies)
        {
            if (slot.live)
                mImpl->DestroyBodySlot(slot);
        }
        mImpl->bodies.clear();
        mImpl->shapes.clear();

        delete mImpl;
    }

    JPH::PhysicsSystem& JoltPhysicsWorld::Impl() { return mImpl->physicsSystem; }
    JPH::PhysicsSystem const& JoltPhysicsWorld::Impl() const { return mImpl->physicsSystem; }

    JPH::BodyID JoltPhysicsWorld::GetBodyID(PhysicsBodyHandle handle) const
    {
        auto* slot = mImpl->ResolveBody(handle);
        return slot ? slot->bodyId : JPH::BodyID{};
    }

    PhysicsBodyHandle JoltPhysicsWorld::GetBodyHandle(JPH::BodyID const& id) const
    {
        if (id.IsInvalid() || id.GetIndex() >= mImpl->handlesByID.size())
            return {};
        auto handle = mImpl->handlesByID[id.GetIndex()];
        return GetBodyID(handle) == id ? handle : PhysicsBodyHandle{};
    }

    JPH::Shape const* JoltPhysicsWorld::GetShape(PhysicsShapeHandle handle) const
    {
        auto* slot = mImpl->ResolveShape(handle);
        return slot ? slot->shape.GetPtr() : nullptr;
    }

    PhysicsStatus JoltPhysicsWorld::CreateConstraint(PhysicsBodyHandle first, PhysicsBodyHandle second,
                                                     JPH::TwoBodyConstraintSettings const& settings,
                                                     PhysicsConstraintHandle& outHandle)
    {
        outHandle = {};
        auto a = GetBodyID(first), b = GetBodyID(second);
        if ((a.IsInvalid() && first != PhysicsBodyHandle{}) || (b.IsInvalid() && second != PhysicsBodyHandle{}))
            return PhysicsStatus::InvalidHandle;
        if (a == b)
            return PhysicsStatus::InvalidArgument;

        auto& bodies = Impl().GetBodyInterface();
        JPH::Ref<JPH::TwoBodyConstraint> joint = bodies.CreateConstraint(&settings, a, b);
        if (!joint)
            return PhysicsStatus::JoltFailure;
        uint32_t index;
        if (mImpl->freeConstraints.empty())
        {
            index = static_cast<uint32_t>(mImpl->constraints.size());
            mImpl->constraints.emplace_back();
        }
        else
        {
            index = mImpl->freeConstraints.back();
            mImpl->freeConstraints.pop_back();
        }
        auto& slot = mImpl->constraints[index];
        slot.constraint = joint;
        Impl().AddConstraint(joint);
        if (joint->GetEnabled())
            bodies.ActivateConstraint(joint);
        outHandle = {index, slot.generation};
        return PhysicsStatus::Ok;
    }

    JPH::TwoBodyConstraint const* JoltPhysicsWorld::GetConstraint(PhysicsConstraintHandle handle) const
    {
        if (handle.index >= mImpl->constraints.size())
            return nullptr;
        auto const& slot = mImpl->constraints[handle.index];
        return handle.generation == slot.generation ? slot.constraint.GetPtr() : nullptr;
    }

    JPH::TwoBodyConstraint* JoltPhysicsWorld::GetConstraint(PhysicsConstraintHandle handle)
    {
        return const_cast<JPH::TwoBodyConstraint*>(std::as_const(*this).GetConstraint(handle));
    }

    bool JoltPhysicsWorld::IsConstraintValid(PhysicsConstraintHandle handle) const
    {
        return GetConstraint(handle) != nullptr;
    }

    uint32_t JoltPhysicsWorld::GetConstraintCount() const
    {
        return uint32_t(mImpl->constraints.size() - mImpl->freeConstraints.size());
    }

    PhysicsStatus JoltPhysicsWorld::DestroyConstraint(PhysicsConstraintHandle handle)
    {
        if (!IsConstraintValid(handle))
            return PhysicsStatus::InvalidHandle;
        mImpl->RemoveConstraint(handle.index);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetConstraintEnabled(PhysicsConstraintHandle handle, bool enabled)
    {
        auto* c = GetConstraint(handle);
        if (!c)
            return PhysicsStatus::InvalidHandle;
        c->SetEnabled(enabled);
        Impl().GetBodyInterface().ActivateConstraint(c);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::IsConstraintEnabled(PhysicsConstraintHandle handle, bool& outEnabled) const
    {
        auto* c = GetConstraint(handle);
        if (!c)
            return PhysicsStatus::InvalidHandle;
        outEnabled = c->GetEnabled();
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::CreateShape(PhysicsShapeDesc const& desc, PhysicsShapeHandle& outHandle)
    {
        outHandle = {};
        JPH::Shape::ShapeResult result;
        switch (desc.type)
        {
        case PhysicsShapeType::Box:
            {
                if (!Finite(desc.halfExtent) ||
                    !(desc.halfExtent.x > 0.0f && desc.halfExtent.y > 0.0f && desc.halfExtent.z > 0.0f))
                    return PhysicsStatus::InvalidArgument;
                JPH::BoxShapeSettings settings(ToJolt(desc.halfExtent));
                settings.SetEmbedded();
                result = settings.Create();
                break;
            }
        case PhysicsShapeType::Sphere:
            {
                if (!std::isfinite(desc.radius) || !(desc.radius > 0.0f))
                    return PhysicsStatus::InvalidArgument;
                JPH::SphereShapeSettings settings(desc.radius);
                settings.SetEmbedded();
                result = settings.Create();
                break;
            }
        case PhysicsShapeType::Capsule:
            {
                if (!std::isfinite(desc.radius) || !std::isfinite(desc.halfHeight) ||
                    !(desc.radius > 0.0f && desc.halfHeight > 0.0f))
                    return PhysicsStatus::InvalidArgument;
                JPH::CapsuleShapeSettings settings(desc.halfHeight, desc.radius);
                settings.SetEmbedded();
                result = settings.Create();
                break;
            }
        default:
            return PhysicsStatus::InvalidArgument;
        }

        if (result.HasError())
            return PhysicsStatus::JoltFailure;

        uint32_t index;
        if (!mImpl->freeShapes.empty())
        {
            index = mImpl->freeShapes.back();
            mImpl->freeShapes.pop_back();
        }
        else
        {
            index = static_cast<uint32_t>(mImpl->shapes.size());
            mImpl->shapes.push_back({});
        }

        State::ShapeSlot& slot = mImpl->shapes[index];
        slot.live = true;
        slot.refCount = 0;
        slot.shape = result.Get();
        outHandle = PhysicsShapeHandle{.index = index, .generation = slot.generation};
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::DestroyShape(PhysicsShapeHandle handle)
    {
        State::ShapeSlot* slot = mImpl->ResolveShape(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;
        if (slot->refCount != 0)
            return PhysicsStatus::InvalidArgument;

        slot->live = false;
        slot->shape = nullptr;
        ++slot->generation;
        mImpl->freeShapes.push_back(handle.index);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::CreateBody(PhysicsBodyDesc const& desc, PhysicsBodyHandle& outHandle)
    {
        outHandle = {};
        if (Impl().GetNumBodies() >= mDesc.maxBodies)
            return PhysicsStatus::CapacityExceeded;
        if ((desc.layer != kPhysicsLayerNonMoving && desc.layer != kPhysicsLayerMoving) ||
            desc.motion > PhysicsMotionType::Dynamic || desc.activation > PhysicsActivation::DontActivate ||
            !ValidProperties(desc.properties) || !ValidPose(desc.pose) || !Finite(desc.linearVelocity) ||
            !Finite(desc.angularVelocity) ||
            (desc.motion == PhysicsMotionType::Static &&
             (desc.linearVelocity != float3(0) || desc.angularVelocity != float3(0))))
            return PhysicsStatus::InvalidArgument;

        State::ShapeSlot* shape = mImpl->ResolveShape(desc.shape);
        if (!shape)
            return PhysicsStatus::InvalidHandle;

        JPH::BodyCreationSettings settings(shape->shape, ToJoltR(desc.pose.position), ToJolt(desc.pose.rotation),
                                           ToJolt(desc.motion), static_cast<JPH::ObjectLayer>(desc.layer));
        JPH::BodyInterface& bodyInterface = Impl().GetBodyInterface();
        settings.mIsSensor = desc.sensor;
        settings.mAllowDynamicOrKinematic = true;
        auto const& props = desc.properties;
        settings.mFriction = props.friction;
        settings.mRestitution = props.restitution;
        settings.mLinearDamping = props.linearDamping;
        settings.mAngularDamping = props.angularDamping;
        settings.mGravityFactor = props.gravityFactor;
        settings.mAllowSleeping = props.allowSleeping;
        settings.mMotionQuality = MotionQuality(props);
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
        settings.mMassPropertiesOverride = MassProperties(*shape->shape, props);
        JPH::BodyID bodyId = bodyInterface.CreateAndAddBody(settings, ToJolt(desc.activation));
        if (bodyId.IsInvalid())
            return PhysicsStatus::JoltFailure;

        if (desc.linearVelocity != float3(0.0f) || desc.angularVelocity != float3(0.0f))
        {
            bodyInterface.SetLinearAndAngularVelocity(bodyId, ToJolt(desc.linearVelocity),
                                                      ToJolt(desc.angularVelocity));
        }

        uint32_t index;
        if (!mImpl->freeBodies.empty())
        {
            index = mImpl->freeBodies.back();
            mImpl->freeBodies.pop_back();
        }
        else
        {
            index = static_cast<uint32_t>(mImpl->bodies.size());
            mImpl->bodies.push_back({});
        }

        State::BodySlot& slot = mImpl->bodies[index];
        slot.live = true;
        slot.shape = desc.shape;
        slot.bodyId = bodyId;
        bodyInterface.SetUserData(bodyId, (static_cast<uint64_t>(slot.generation) << 32u) | index);
        mImpl->handlesByID[bodyId.GetIndex()] = {index, slot.generation};
        ++shape->refCount;
        ++mBodyCount;
        outHandle = PhysicsBodyHandle{.index = index, .generation = slot.generation};
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::DestroyBody(PhysicsBodyHandle handle)
    {
        State::BodySlot* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;

        for (uint32_t i = 0; i < mImpl->constraints.size(); ++i)
        {
            auto const& c = mImpl->constraints[i].constraint;
            if (c && (c->GetBody1()->GetID() == slot->bodyId || c->GetBody2()->GetID() == slot->bodyId))
                mImpl->RemoveConstraint(i);
        }
        mImpl->DestroyBodySlot(*slot);
        mImpl->freeBodies.push_back(handle.index);
        --mBodyCount;
        return PhysicsStatus::Ok;
    }

    bool JoltPhysicsWorld::IsBodyValid(PhysicsBodyHandle handle) const { return mImpl->ResolveBody(handle) != nullptr; }

    PhysicsStatus JoltPhysicsWorld::SetBodyPose(PhysicsBodyHandle handle, PhysicsBodyPose const& pose,
                                                PhysicsActivation activation)
    {
        State::BodySlot* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;
        if (!ValidPose(pose) || activation > PhysicsActivation::DontActivate)
            return PhysicsStatus::InvalidArgument;
        Impl().GetBodyInterface().SetPositionAndRotation(slot->bodyId, ToJoltR(pose.position), ToJolt(pose.rotation),
                                                         ToJolt(activation));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::GetBodyPose(PhysicsBodyHandle handle, PhysicsBodyPose& outPose) const
    {
        State::BodySlot const* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;

        JPH::BodyInterface const& bodyInterface = Impl().GetBodyInterface();
        outPose.position = FromJoltR(bodyInterface.GetPosition(slot->bodyId));
        outPose.rotation = FromJolt(bodyInterface.GetRotation(slot->bodyId));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetLinearVelocity(PhysicsBodyHandle handle, float3 const& velocity)
    {
        State::BodySlot* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;
        if (!Finite(velocity) || Impl().GetBodyInterface().GetMotionType(slot->bodyId) == JPH::EMotionType::Static)
            return PhysicsStatus::InvalidArgument;
        Impl().GetBodyInterface().SetLinearVelocity(slot->bodyId, ToJolt(velocity));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::ResetBody(PhysicsBodyHandle handle, PhysicsBodyPose const& pose)
    {
        auto status = SetBodyPose(handle, pose);
        if (status == PhysicsStatus::Ok)
            Impl().GetBodyInterface().SetLinearAndAngularVelocity(mImpl->ResolveBody(handle)->bodyId,
                                                                  JPH::Vec3::sZero(), JPH::Vec3::sZero());
        return status;
    }

    PhysicsStatus JoltPhysicsWorld::GetLinearVelocity(PhysicsBodyHandle handle, float3& outVelocity) const
    {
        State::BodySlot const* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;
        outVelocity = FromJolt(Impl().GetBodyInterface().GetLinearVelocity(slot->bodyId));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::AddForce(PhysicsBodyHandle handle, float3 const& force)
    {
        State::BodySlot* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;
        if (!Finite(force) || Impl().GetBodyInterface().GetMotionType(slot->bodyId) != JPH::EMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        Impl().GetBodyInterface().AddForce(slot->bodyId, ToJolt(force));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::AddImpulse(PhysicsBodyHandle handle, float3 const& impulse)
    {
        State::BodySlot* slot = mImpl->ResolveBody(handle);
        if (!slot)
            return PhysicsStatus::InvalidHandle;
        if (!Finite(impulse) || Impl().GetBodyInterface().GetMotionType(slot->bodyId) != JPH::EMotionType::Dynamic)
            return PhysicsStatus::InvalidArgument;
        Impl().GetBodyInterface().AddImpulse(slot->bodyId, ToJolt(impulse));
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::RayCast(PhysicsRayDesc const& ray, PhysicsRayHit& outHit) const
    {
        outHit = {};
        float const directionLength = length(ray.direction);
        if (!Finite(ray.origin) || !std::isfinite(directionLength) || !(directionLength > 1e-6f) ||
            !std::isfinite(ray.maxDistance) || !(ray.maxDistance > 0.0f))
            return PhysicsStatus::InvalidArgument;

        JPH::RRayCast const cast(ToJoltR(ray.origin), ToJolt(ray.direction / directionLength * ray.maxDistance));
        JPH::RayCastResult hit;
        QueryLayerFilter const layerFilter(ray.layerMask);
        if (!Impl().GetNarrowPhaseQuery().CastRay(cast, hit, {}, layerFilter, mImpl->contacts))
            return PhysicsStatus::NoHit;

        JPH::BodyInterface const& bodyInterface = Impl().GetBodyInterface();
        auto body = GetBodyHandle(hit.mBodyID);
        JPH::RVec3 const position = cast.GetPointOnRay(hit.mFraction);
        JPH::Vec3 const normal =
            bodyInterface.GetTransformedShape(hit.mBodyID).GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, position);
        outHit = {
            .body = body,
            .position = FromJoltR(position),
            .normal = FromJolt(normal),
            .distance = hit.mFraction * ray.maxDistance,
        };
        return PhysicsStatus::Ok;
    }

    void JoltPhysicsWorld::EnableContactEvents() { mImpl->physicsSystem.SetContactListener(&mImpl->contacts); }

    Core::Vector<PhysicsContact> JoltPhysicsWorld::TakeContacts()
    {
        auto& contacts = mImpl->contacts;
        std::lock_guard lock(contacts.mutex);
        Core::Vector<PhysicsContact> result(mImpl->allocator);
        result.swap(contacts.pending);
        std::stable_sort(result.begin(), result.end(), [](auto& a, auto& b)
                         { return std::tie(a.first.index, a.second.index) < std::tie(b.first.index, b.second.index); });
        return result;
    }

    PhysicsStatus JoltPhysicsWorld::Step(float deltaSeconds, int collisionSteps)
    {
        if (!NonNegative(deltaSeconds) || collisionSteps < 1)
            return PhysicsStatus::InvalidArgument;
        auto result =
            mImpl->physicsSystem.Update(deltaSeconds, collisionSteps, &mImpl->tempAllocator, mImpl->jobSystem.get());
        return result == JPH::EPhysicsUpdateError::None ? PhysicsStatus::Ok : PhysicsStatus::CapacityExceeded;
    }

    void JoltPhysicsWorld::OptimizeBroadPhase() { mImpl->physicsSystem.OptimizeBroadPhase(); }
} // namespace Foundation::Physics
