#pragma once
#include <Math/Math.hpp>
#include <array>
#include <cfloat>
#include <cstdint>
#include <numbers>
#include <span>
#include <variant>

namespace Foundation::Physics
{
    using Math::float3;

    struct PhysicsConstraintHandle
    {
        uint32_t index{~0u};
        uint32_t generation{};
        [[nodiscard]] bool IsValid() const { return index != ~0u; }
        [[nodiscard]] bool operator==(PhysicsConstraintHandle const&) const = default;
    };

    // World-space anchors and axes, metres and radians. Initial relative pose is the zero reference.
    struct PhysicsSpring
    {
        float frequency{}; // Hz, zero for a hard limit
        float damping{1}; // damping ratio
    };

    enum class PhysicsMotorMode
    {
        Off,
        Velocity,
        Position,
        PositionAndVelocity
    };

    struct PhysicsMotor
    {
        PhysicsMotorMode mode{};
        float position{}, velocity{};
        float maxForce{FLT_MAX}; // Torque for a hinge
        PhysicsSpring spring{2, 1};
    };

    // Vector targets are expressed in constraint space. Rotational force limits are torques.
    struct PhysicsAxisMotor
    {
        PhysicsMotorMode mode{};
        float maxForce{FLT_MAX};
        PhysicsSpring spring{2, 1};
    };
    struct PhysicsSwingTwistMotors
    {
        PhysicsAxisMotor swing{}, twist{};
        Math::quat orientation{0, 0, 0, 1};
        float3 angularVelocity{};
    };
    struct PhysicsSixDOFMotors
    {
        std::array<PhysicsAxisMotor, 6> axes{}; // Translation XYZ, rotation XYZ
        float3 position{}, velocity{};
        Math::quat orientation{0, 0, 0, 1};
        float3 angularVelocity{};
    };

    struct PhysicsFixed
    {
    };
    struct PhysicsPoint
    {
        float3 anchor{};
    };
    struct PhysicsHinge
    {
        float3 anchor{}, axis{0, 1, 0};
        float min{-std::numbers::pi_v<float>}, max{std::numbers::pi_v<float>};
        PhysicsSpring spring{};
        float friction{};
    };
    struct PhysicsSlider
    {
        float3 anchor{}, axis{1, 0, 0};
        float min{-FLT_MAX}, max{FLT_MAX};
        PhysicsSpring spring{};
        float friction{};
    };
    struct PhysicsDistance
    {
        float3 first{}, second{};
        float min{-1}, max{-1}; // -1 uses the initial distance
        PhysicsSpring spring{};
    };
    struct PhysicsCone
    {
        float3 anchor{}, axis{1, 0, 0};
        float halfAngle{};
    };
    struct PhysicsSwingTwist
    {
        float3 anchor{}, twistAxis{1, 0, 0}, planeAxis{0, 1, 0};
        float normalHalfAngle{}, planeHalfAngle{}, twistMin{}, twistMax{}, friction{};
    };
    struct PhysicsAxisLimit
    {
        // Default is free. Set both to zero to lock the axis.
        float min{-FLT_MAX}, max{FLT_MAX};
        float friction{};
    };
    struct PhysicsSixDOF
    {
        float3 anchor{}, axisX{1, 0, 0}, axisY{0, 1, 0};
        std::array<PhysicsAxisLimit, 6> limits{}; // Translation XYZ, rotation XYZ
        std::array<PhysicsSpring, 3> translationSprings{};
    };
    struct PhysicsGear
    {
        float3 firstAxis{1, 0, 0}, secondAxis{1, 0, 0};
        float ratio{1};
    };
    struct PhysicsRackAndPinion
    {
        float3 hingeAxis{1, 0, 0}, sliderAxis{1, 0, 0};
        float ratio{1}; // radians per metre
    };
    struct PhysicsPulley
    {
        float3 first{}, second{}, fixedFirst{}, fixedSecond{};
        float ratio{1}, min{}, max{-1}; // -1 uses the initial rope length
    };
    struct PhysicsPathPoint
    {
        float3 position{}, tangent{1, 0, 0}, normal{0, 1, 0};
    };
    struct PhysicsPath
    {
        // Hermite points in the first body's local space. Copied during creation.
        std::span<PhysicsPathPoint const> points;
        float fraction{}; // segment index + parameter
        bool looping{};
        float friction{};
    };

    using PhysicsConstraintDesc =
        std::variant<PhysicsFixed, PhysicsPoint, PhysicsHinge, PhysicsSlider, PhysicsDistance, PhysicsCone,
                     PhysicsSwingTwist, PhysicsSixDOF, PhysicsGear, PhysicsRackAndPinion, PhysicsPulley, PhysicsPath>;
} // namespace Foundation::Physics
