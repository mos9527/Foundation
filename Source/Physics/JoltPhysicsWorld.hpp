#pragma once
#include <Core/JobSystem.hpp>
#include <Math/Math.hpp>
#include <cstdint>
#include "PhysicsConstraints.hpp"

namespace JPH
{
    class PhysicsSystem;
    class BodyID;
    class TwoBodyConstraint;
    class TwoBodyConstraintSettings;
    class Shape;
} // namespace JPH

namespace Foundation::Physics
{
    using Math::float3;
    using Math::quat;

    enum class PhysicsStatus : uint32_t
    {
        Ok = 0,
        InvalidArgument = 1,
        InvalidHandle = 2,
        CapacityExceeded = 3,
        JoltFailure = 4,
        NoHit = 5,
    };

    enum class PhysicsShapeType : uint32_t
    {
        Box = 0,
        Sphere = 1,
        Capsule = 2,
    };

    enum class PhysicsMotionType : uint32_t
    {
        Static = 0,
        Kinematic = 1,
        Dynamic = 2,
    };

    enum class PhysicsActivation : uint32_t
    {
        Activate = 0,
        DontActivate = 1,
    };

    inline constexpr uint32_t kPhysicsLayerNonMoving = 0u;
    inline constexpr uint32_t kPhysicsLayerMoving = 1u;

    struct PhysicsShapeHandle
    {
        uint32_t index{~0u};
        uint32_t generation{0};
        [[nodiscard]] bool IsValid() const { return index != ~0u; }
        [[nodiscard]] bool operator==(PhysicsShapeHandle const&) const = default;
    };

    struct PhysicsBodyHandle
    {
        uint32_t index{~0u};
        uint32_t generation{0};
        [[nodiscard]] bool IsValid() const { return index != ~0u; }
        [[nodiscard]] bool operator==(PhysicsBodyHandle const&) const = default;
    };

    struct PhysicsWorldDesc
    {
        uint32_t maxBodies{1024};
        uint32_t numBodyMutexes{0};
        uint32_t maxBodyPairs{1024};
        uint32_t maxContactConstraints{1024};
        uint32_t maxJobs{2048};
        uint32_t maxBarriers{8};
        size_t tempAllocatorBytes{10u * 1024u * 1024u};
        float3 gravity{0.0f, -9.81f, 0.0f};
    };

    struct PhysicsShapeDesc
    {
        PhysicsShapeType type{PhysicsShapeType::Box};
        float3 halfExtent{0.5f, 0.5f, 0.5f};
        float radius{0.5f};
        float halfHeight{0.5f};
    };

    struct PhysicsBodyPose
    {
        float3 position{0.0f, 0.0f, 0.0f};
        quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    };

    struct PhysicsBodyProperties
    {
        // Zero mass or all-zero local diagonal inertia requests automatic calculation from the shape.
        float mass{};
        float3 inertia{};
        float friction{0.2f}, restitution{};
        float linearDamping{0.05f}, angularDamping{0.05f};
        float gravityFactor{1};
        bool continuous{}; // Jolt linear cast CCD
        bool allowSleeping{true};
    };

    struct PhysicsBodyDesc
    {
        PhysicsShapeHandle shape{};
        PhysicsBodyPose pose{};
        PhysicsMotionType motion{PhysicsMotionType::Dynamic};
        uint32_t layer{kPhysicsLayerMoving};
        PhysicsActivation activation{PhysicsActivation::Activate};
        float3 linearVelocity{0.0f, 0.0f, 0.0f};
        float3 angularVelocity{0.0f, 0.0f, 0.0f};
        bool sensor{};
        PhysicsBodyProperties properties{};
    };

    struct PhysicsContact
    {
        PhysicsBodyHandle first, second;
        float3 point{}, normal{}; // Normal points from first toward second.
        bool sensor{}, entered{};
    };

    struct PhysicsRayDesc
    {
        float3 origin{0.0f, 0.0f, 0.0f};
        float3 direction{0.0f, 0.0f, -1.0f};
        float maxDistance{1000.0f};
        uint32_t layerMask{~0u};
    };

    struct PhysicsRayHit
    {
        PhysicsBodyHandle body{};
        float3 position{0.0f, 0.0f, 0.0f};
        float3 normal{0.0f, 1.0f, 0.0f};
        float distance{0.0f};
    };

    class JoltPhysicsWorld
    {
    public:
        // A null job pool runs the simulation synchronously on the calling thread.
        explicit JoltPhysicsWorld(Core::JobSystem* jobs = nullptr, PhysicsWorldDesc const& desc = {});
        ~JoltPhysicsWorld();

        JoltPhysicsWorld(JoltPhysicsWorld const&) = delete;
        JoltPhysicsWorld& operator=(JoltPhysicsWorld const&) = delete;
        JoltPhysicsWorld(JoltPhysicsWorld&&) = delete;
        JoltPhysicsWorld& operator=(JoltPhysicsWorld&&) = delete;

        [[nodiscard]] PhysicsStatus CreateShape(PhysicsShapeDesc const& desc, PhysicsShapeHandle& outHandle);
        [[nodiscard]] PhysicsStatus DestroyShape(PhysicsShapeHandle handle);

        [[nodiscard]] PhysicsStatus CreateBody(PhysicsBodyDesc const& desc, PhysicsBodyHandle& outHandle);
        [[nodiscard]] PhysicsStatus DestroyBody(PhysicsBodyHandle handle);
        [[nodiscard]] bool IsBodyValid(PhysicsBodyHandle handle) const;

        [[nodiscard]] PhysicsStatus SetBodyPose(PhysicsBodyHandle handle, PhysicsBodyPose const& pose,
                                                PhysicsActivation activation = PhysicsActivation::Activate);
        [[nodiscard]] PhysicsStatus GetBodyPose(PhysicsBodyHandle handle, PhysicsBodyPose& outPose) const;
        [[nodiscard]] PhysicsStatus SetLinearVelocity(PhysicsBodyHandle handle, float3 const& velocity);
        [[nodiscard]] PhysicsStatus ResetBody(PhysicsBodyHandle handle, PhysicsBodyPose const& pose);
        [[nodiscard]] PhysicsStatus GetLinearVelocity(PhysicsBodyHandle handle, float3& outVelocity) const;
        [[nodiscard]] PhysicsStatus AddForce(PhysicsBodyHandle handle, float3 const& force);
        [[nodiscard]] PhysicsStatus AddImpulse(PhysicsBodyHandle handle, float3 const& impulse);
        [[nodiscard]] PhysicsStatus SetAngularVelocity(PhysicsBodyHandle handle, float3 const& velocity);
        [[nodiscard]] PhysicsStatus GetAngularVelocity(PhysicsBodyHandle handle, float3& outVelocity) const;
        [[nodiscard]] PhysicsStatus AddForce(PhysicsBodyHandle handle, float3 const& force, float3 const& worldPoint);
        [[nodiscard]] PhysicsStatus AddImpulse(PhysicsBodyHandle handle, float3 const& impulse,
                                               float3 const& worldPoint);
        [[nodiscard]] PhysicsStatus AddTorque(PhysicsBodyHandle handle, float3 const& torque);
        [[nodiscard]] PhysicsStatus AddAngularImpulse(PhysicsBodyHandle handle, float3 const& impulse);
        [[nodiscard]] PhysicsStatus GetBodyProperties(PhysicsBodyHandle handle,
                                                      PhysicsBodyProperties& outProperties) const;
        [[nodiscard]] PhysicsStatus SetBodyProperties(PhysicsBodyHandle handle,
                                                      PhysicsBodyProperties const& properties);
        // Motion changes select the corresponding moving or non-moving collision layer.
        [[nodiscard]] PhysicsStatus SetMotionType(PhysicsBodyHandle handle, PhysicsMotionType motion);
        [[nodiscard]] PhysicsStatus GetMotionType(PhysicsBodyHandle handle, PhysicsMotionType& outMotion) const;
        [[nodiscard]] PhysicsStatus MoveKinematic(PhysicsBodyHandle handle, PhysicsBodyPose const& target,
                                                  float deltaSeconds);
        [[nodiscard]] PhysicsStatus SetBodyActive(PhysicsBodyHandle handle, bool active);
        [[nodiscard]] PhysicsStatus IsBodyActive(PhysicsBodyHandle handle, bool& outActive) const;

        // An empty endpoint anchors to the world. Destroying a body removes its managed constraints.
        [[nodiscard]] PhysicsStatus CreateConstraint(PhysicsBodyHandle first, PhysicsBodyHandle second,
                                                     PhysicsConstraintDesc const& desc,
                                                     PhysicsConstraintHandle& outHandle);
        [[nodiscard]] PhysicsStatus DestroyConstraint(PhysicsConstraintHandle handle);
        [[nodiscard]] bool IsConstraintValid(PhysicsConstraintHandle handle) const;
        [[nodiscard]] uint32_t GetConstraintCount() const;
        [[nodiscard]] PhysicsStatus SetConstraintEnabled(PhysicsConstraintHandle handle, bool enabled);
        [[nodiscard]] PhysicsStatus IsConstraintEnabled(PhysicsConstraintHandle handle, bool& outEnabled) const;
        // Hinge, slider and path. Path position is a segment fraction.
        [[nodiscard]] PhysicsStatus SetConstraintMotor(PhysicsConstraintHandle handle, PhysicsMotor const& motor);

        [[nodiscard]] PhysicsStatus SetSwingTwistMotors(PhysicsConstraintHandle handle,
                                                        PhysicsSwingTwistMotors const& motors);
        [[nodiscard]] PhysicsStatus SetSixDOFMotors(PhysicsConstraintHandle handle, PhysicsSixDOFMotors const& motors);

        // Link Foundation_PhysicsNative and include the relevant Jolt headers for native access.
        // Borrowed references. Use between steps. Leave managed lifetimes to this world.
        // Use kPhysicsLayerMoving or kPhysicsLayerNonMoving for native bodies.
        // Remove native-only objects before their endpoints and the world are destroyed.
        [[nodiscard]] JPH::PhysicsSystem& Impl();
        [[nodiscard]] JPH::PhysicsSystem const& Impl() const;
        [[nodiscard]] JPH::BodyID GetBodyID(PhysicsBodyHandle handle) const;
        [[nodiscard]] PhysicsBodyHandle GetBodyHandle(JPH::BodyID const& id) const;
        [[nodiscard]] JPH::Shape const* GetShape(PhysicsShapeHandle handle) const;
        [[nodiscard]] JPH::TwoBodyConstraint* GetConstraint(PhysicsConstraintHandle handle);
        [[nodiscard]] JPH::TwoBodyConstraint const* GetConstraint(PhysicsConstraintHandle handle) const;
        [[nodiscard]] PhysicsStatus CreateConstraint(PhysicsBodyHandle first, PhysicsBodyHandle second,
                                                     JPH::TwoBodyConstraintSettings const& settings,
                                                     PhysicsConstraintHandle& outHandle);

        // Handle-based queries and events only include Foundation-managed bodies.
        [[nodiscard]] PhysicsStatus RayCast(PhysicsRayDesc const& ray, PhysicsRayHit& outHit) const;

        void EnableContactEvents();
        Core::Vector<PhysicsContact> TakeContacts();
        [[nodiscard]] PhysicsStatus Step(float deltaSeconds, int collisionSteps = 1);
        void OptimizeBroadPhase();

        [[nodiscard]] uint32_t GetBodyCount() const { return mBodyCount; }
        [[nodiscard]] uint32_t GetMaxBodies() const { return mDesc.maxBodies; }

    private:
        struct State;
        State* mImpl{};
        PhysicsWorldDesc mDesc{};
        uint32_t mBodyCount{0};
    };
} // namespace Foundation::Physics
