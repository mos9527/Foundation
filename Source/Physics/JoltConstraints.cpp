#include "JoltConversions.hpp"

#include <Jolt/Physics/Constraints/ConeConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/GearConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PathConstraint.h>
#include <Jolt/Physics/Constraints/PathConstraintPathHermite.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/PulleyConstraint.h>
#include <Jolt/Physics/Constraints/RackAndPinionConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>

namespace Foundation::Physics
{
    using namespace Detail;
    namespace
    {
        constexpr float Pi = std::numbers::pi_v<float>;

        bool Axis(float3 v)
        {
            float len = dot(v, v);
            return len > 1.e-12f && std::isfinite(len);
        }

        bool Frame(float3 x, float3 y)
        {
            return Axis(x) && Axis(y) && std::abs(dot(normalize(x), normalize(y))) < 1.e-5f;
        }

        bool Spring(PhysicsSpring value, JPH::SpringSettings& settings)
        {
            if (!NonNegative(value.frequency) || !NonNegative(value.damping))
                return false;
            settings = JPH::SpringSettings(JPH::ESpringMode::FrequencyAndDamping, value.frequency, value.damping);
            return true;
        }

        bool ConfigureMotor(PhysicsAxisMotor const& motor, JPH::MotorSettings& settings, JPH::EMotorState& state)
        {
            if (!NonNegative(motor.maxForce) || !Spring(motor.spring, settings.mSpringSettings))
                return false;
            settings.SetForceLimit(motor.maxForce);
            settings.SetTorqueLimit(motor.maxForce);
            switch (motor.mode)
            {
            case PhysicsMotorMode::Off:
                state = JPH::EMotorState::Off;
                break;
            case PhysicsMotorMode::Position:
                state = JPH::EMotorState::Position;
                break;
            case PhysicsMotorMode::Velocity:
                state = JPH::EMotorState::Velocity;
                break;
            case PhysicsMotorMode::PositionAndVelocity:
                state = JPH::EMotorState::PositionAndVelocity;
                break;
            default:
                return false;
            }
            return true;
        }

        bool Configure(PhysicsFixed const&, JPH::FixedConstraintSettings& s)
        {
            s.mAutoDetectPoint = true;
            return true;
        }

        bool Configure(PhysicsPoint const& d, JPH::PointConstraintSettings& s)
        {
            s.mPoint1 = s.mPoint2 = ToJoltR(d.anchor);
            return Finite(d.anchor);
        }

        template <class Desc, class Settings>
        bool ConfigureLinearOrAngularLimit(Desc const& d, Settings& s)
        {
            if (!Finite(d.anchor) || !Axis(d.axis) || !NonNegative(d.friction) || !NonNegative(-d.min) ||
                !NonNegative(d.max) || (d.min == d.max && d.spring.frequency == 0))
                return false;
            s.mPoint1 = s.mPoint2 = ToJoltR(d.anchor);
            s.mNormalAxis1 = s.mNormalAxis2 = ToJolt(normalize(d.axis)).GetNormalizedPerpendicular();
            s.mLimitsMin = d.min;
            s.mLimitsMax = d.max;
            return Spring(d.spring, s.mLimitsSpringSettings);
        }

        bool Configure(PhysicsHinge const& d, JPH::HingeConstraintSettings& s)
        {
            if (d.min < -Pi || d.max > Pi || !ConfigureLinearOrAngularLimit(d, s))
                return false;
            s.mHingeAxis1 = s.mHingeAxis2 = ToJolt(normalize(d.axis));
            s.mMaxFrictionTorque = d.friction;
            return true;
        }

        bool Configure(PhysicsSlider const& d, JPH::SliderConstraintSettings& s)
        {
            if (!ConfigureLinearOrAngularLimit(d, s))
                return false;
            s.mSliderAxis1 = s.mSliderAxis2 = ToJolt(normalize(d.axis));
            s.mMaxFrictionForce = d.friction;
            return true;
        }

        bool Configure(PhysicsDistance const& d, JPH::DistanceConstraintSettings& s)
        {
            s.mPoint1 = ToJoltR(d.first);
            s.mPoint2 = ToJoltR(d.second);
            s.mMinDistance = d.min;
            s.mMaxDistance = d.max;
            return Finite(d.first) && Finite(d.second) && (d.min == -1 || NonNegative(d.min)) &&
                (d.max == -1 || (NonNegative(d.max) && d.min <= d.max)) && Spring(d.spring, s.mLimitsSpringSettings);
        }

        bool Configure(PhysicsCone const& d, JPH::ConeConstraintSettings& s)
        {
            if (!Finite(d.anchor) || !Axis(d.axis) || !(d.halfAngle >= 0 && d.halfAngle <= Pi))
                return false;
            s.mPoint1 = s.mPoint2 = ToJoltR(d.anchor);
            s.mTwistAxis1 = s.mTwistAxis2 = ToJolt(normalize(d.axis));
            s.mHalfConeAngle = d.halfAngle;
            return true;
        }

        bool Configure(PhysicsSwingTwist const& d, JPH::SwingTwistConstraintSettings& s)
        {
            if (!Finite(d.anchor) || !Frame(d.twistAxis, d.planeAxis) || !NonNegative(d.friction) ||
                !(d.normalHalfAngle >= 0 && d.normalHalfAngle <= Pi && d.planeHalfAngle >= 0 &&
                  d.planeHalfAngle <= Pi && d.twistMin >= -Pi && d.twistMin <= d.twistMax && d.twistMax <= Pi))
                return false;
            s.mPosition1 = s.mPosition2 = ToJoltR(d.anchor);
            s.mTwistAxis1 = s.mTwistAxis2 = ToJolt(normalize(d.twistAxis));
            s.mPlaneAxis1 = s.mPlaneAxis2 = ToJolt(normalize(d.planeAxis));
            s.mNormalHalfConeAngle = d.normalHalfAngle;
            s.mPlaneHalfConeAngle = d.planeHalfAngle;
            s.mTwistMinAngle = d.twistMin;
            s.mTwistMaxAngle = d.twistMax;
            s.mMaxFrictionTorque = d.friction;
            return true;
        }

        bool Configure(PhysicsSixDOF const& d, JPH::SixDOFConstraintSettings& s)
        {
            if (!Finite(d.anchor) || !Frame(d.axisX, d.axisY))
                return false;
            s.mPosition1 = s.mPosition2 = ToJoltR(d.anchor);
            s.mAxisX1 = s.mAxisX2 = ToJolt(normalize(d.axisX));
            s.mAxisY1 = s.mAxisY2 = ToJolt(normalize(d.axisY));
            s.mSwingType = JPH::ESwingType::Pyramid;
            for (size_t i = 0; i < d.limits.size(); ++i)
            {
                auto const& l = d.limits[i];
                if (!NonNegative(l.friction) || !std::isfinite(l.min) || !std::isfinite(l.max) || l.min > l.max)
                    return false;
                if (i < 3 && !Spring(d.translationSprings[i], s.mLimitsSpringSettings[i]))
                    return false;
                s.mMaxFriction[i] = l.friction;
                if (l.min == -FLT_MAX && l.max == FLT_MAX)
                    continue;
                if (i >= 3 && (l.min < -Pi || l.max > Pi))
                    return false;
                auto axis = static_cast<JPH::SixDOFConstraintSettings::EAxis>(i);
                if (l.min == 0 && l.max == 0)
                    s.MakeFixedAxis(axis);
                else
                    s.SetLimitedAxis(axis, l.min, l.max);
            }
            return true;
        }

        bool Configure(PhysicsGear const& d, JPH::GearConstraintSettings& s)
        {
            if (!Axis(d.firstAxis) || !Axis(d.secondAxis) || !std::isfinite(d.ratio) || d.ratio == 0)
                return false;
            s.mHingeAxis1 = ToJolt(normalize(d.firstAxis));
            s.mHingeAxis2 = ToJolt(normalize(d.secondAxis));
            s.mRatio = d.ratio;
            return true;
        }

        bool Configure(PhysicsRackAndPinion const& d, JPH::RackAndPinionConstraintSettings& s)
        {
            if (!Axis(d.hingeAxis) || !Axis(d.sliderAxis) || !std::isfinite(d.ratio) || d.ratio == 0)
                return false;
            s.mHingeAxis = ToJolt(normalize(d.hingeAxis));
            s.mSliderAxis = ToJolt(normalize(d.sliderAxis));
            s.mRatio = d.ratio;
            return true;
        }

        bool Configure(PhysicsPulley const& d, JPH::PulleyConstraintSettings& s)
        {
            if (!Finite(d.first) || !Finite(d.second) || !Finite(d.fixedFirst) || !Finite(d.fixedSecond) ||
                !NonNegative(d.ratio) || d.ratio == 0 || !NonNegative(d.min))
                return false;
            s.mBodyPoint1 = ToJoltR(d.first);
            s.mBodyPoint2 = ToJoltR(d.second);
            s.mFixedPoint1 = ToJoltR(d.fixedFirst);
            s.mFixedPoint2 = ToJoltR(d.fixedSecond);
            s.mRatio = d.ratio;
            s.mMinLength = d.min;
            s.mMaxLength =
                d.max == -1 ? distance(d.first, d.fixedFirst) + d.ratio * distance(d.second, d.fixedSecond) : d.max;
            return NonNegative(s.mMaxLength) && d.min <= s.mMaxLength;
        }

        bool Configure(PhysicsPath const& d, JPH::PathConstraintSettings& s)
        {
            if (d.points.size() < 2 || !NonNegative(d.fraction) || !NonNegative(d.friction))
                return false;
            JPH::Ref<JPH::PathConstraintPathHermite> path = new JPH::PathConstraintPathHermite;
            path->SetIsLooping(d.looping);
            auto last = d.looping ? &d.points.back() : nullptr;
            for (auto const& p : d.points)
            {
                if (!Finite(p.position) || !Frame(p.tangent, p.normal) ||
                    (last &&
                     (!Axis(p.position - last->position) || !Axis(normalize(p.normal) + normalize(last->normal)))))
                    return false;
                path->AddPoint(ToJolt(p.position), ToJolt(p.tangent), ToJolt(normalize(p.normal)));
                last = &p;
            }
            if (d.fraction > path->GetPathMaxFraction())
                return false;
            s.mPath = path.GetPtr();
            s.mPathFraction = d.fraction;
            s.mMaxFrictionForce = d.friction;
            return true;
        }
    } // namespace

    PhysicsStatus JoltPhysicsWorld::CreateConstraint(PhysicsBodyHandle first, PhysicsBodyHandle second,
                                                     PhysicsConstraintDesc const& desc,
                                                     PhysicsConstraintHandle& outHandle)
    {
        outHandle = {};
        auto create = [&](auto const& d, auto&& settings)
        {
            if (!Configure(d, settings))
                return PhysicsStatus::InvalidArgument;
            return CreateConstraint(first, second, settings, outHandle);
        };
        return std::visit(
            [&]<typename T>(T const& d)
            {
                if constexpr (std::is_same_v<T, PhysicsFixed>)
                    return create(d, JPH::FixedConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsPoint>)
                    return create(d, JPH::PointConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsHinge>)
                    return create(d, JPH::HingeConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsSlider>)
                    return create(d, JPH::SliderConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsDistance>)
                    return create(d, JPH::DistanceConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsCone>)
                    return create(d, JPH::ConeConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsSwingTwist>)
                    return create(d, JPH::SwingTwistConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsSixDOF>)
                    return create(d, JPH::SixDOFConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsGear>)
                    return create(d, JPH::GearConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsRackAndPinion>)
                    return create(d, JPH::RackAndPinionConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsPulley>)
                    return create(d, JPH::PulleyConstraintSettings{});
                if constexpr (std::is_same_v<T, PhysicsPath>)
                    return create(d, JPH::PathConstraintSettings{});
            },
            desc);
    }

    PhysicsStatus JoltPhysicsWorld::SetConstraintMotor(PhysicsConstraintHandle handle, PhysicsMotor const& motor)
    {
        auto* joint = GetConstraint(handle);
        if (!joint)
            return PhysicsStatus::InvalidHandle;
        JPH::MotorSettings settings;
        JPH::EMotorState state;
        if (!std::isfinite(motor.position) || !std::isfinite(motor.velocity) ||
            !ConfigureMotor({motor.mode, motor.maxForce, motor.spring}, settings, state))
            return PhysicsStatus::InvalidArgument;
        switch (joint->GetSubType())
        {
        case JPH::EConstraintSubType::Hinge:
            {
                auto& c = static_cast<JPH::HingeConstraint&>(*joint);
                c.GetMotorSettings() = settings;
                c.SetTargetAngle(motor.position);
                c.SetTargetAngularVelocity(motor.velocity);
                c.SetMotorState(state);
                break;
            }
        case JPH::EConstraintSubType::Slider:
            {
                auto& c = static_cast<JPH::SliderConstraint&>(*joint);
                c.GetMotorSettings() = settings;
                c.SetTargetPosition(motor.position);
                c.SetTargetVelocity(motor.velocity);
                c.SetMotorState(state);
                break;
            }
        case JPH::EConstraintSubType::Path:
            {
                auto& c = static_cast<JPH::PathConstraint&>(*joint);
                if (!c.GetPath() || motor.position < 0 || motor.position > c.GetPath()->GetPathMaxFraction())
                    return PhysicsStatus::InvalidArgument;
                c.GetPositionMotorSettings() = settings;
                c.SetTargetPathFraction(motor.position);
                c.SetTargetVelocity(motor.velocity);
                c.SetPositionMotorState(state);
                break;
            }
        default:
            return PhysicsStatus::InvalidArgument;
        }
        Impl().GetBodyInterface().ActivateConstraint(joint);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetSwingTwistMotors(PhysicsConstraintHandle handle,
                                                        PhysicsSwingTwistMotors const& motors)
    {
        auto* joint = GetConstraint(handle);
        if (!joint)
            return PhysicsStatus::InvalidHandle;
        JPH::MotorSettings swing, twist;
        JPH::EMotorState swingState, twistState;
        if (joint->GetSubType() != JPH::EConstraintSubType::SwingTwist || !ValidPose({{}, motors.orientation}) ||
            !Finite(motors.angularVelocity) || !ConfigureMotor(motors.swing, swing, swingState) ||
            !ConfigureMotor(motors.twist, twist, twistState))
            return PhysicsStatus::InvalidArgument;

        auto& c = static_cast<JPH::SwingTwistConstraint&>(*joint);
        c.GetSwingMotorSettings() = swing;
        c.GetTwistMotorSettings() = twist;
        c.SetTargetOrientationCS(ToJolt(motors.orientation));
        c.SetTargetAngularVelocityCS(ToJolt(motors.angularVelocity));
        c.SetSwingMotorState(swingState);
        c.SetTwistMotorState(twistState);
        Impl().GetBodyInterface().ActivateConstraint(joint);
        return PhysicsStatus::Ok;
    }

    PhysicsStatus JoltPhysicsWorld::SetSixDOFMotors(PhysicsConstraintHandle handle, PhysicsSixDOFMotors const& motors)
    {
        auto* joint = GetConstraint(handle);
        if (!joint)
            return PhysicsStatus::InvalidHandle;
        if (joint->GetSubType() != JPH::EConstraintSubType::SixDOF ||
            !ValidPose({motors.position, motors.orientation}) || !Finite(motors.velocity) ||
            !Finite(motors.angularVelocity))
            return PhysicsStatus::InvalidArgument;
        JPH::MotorSettings settings[6];
        JPH::EMotorState states[6];
        for (size_t i = 0; i < motors.axes.size(); ++i)
            if (!ConfigureMotor(motors.axes[i], settings[i], states[i]))
                return PhysicsStatus::InvalidArgument;

        auto& c = static_cast<JPH::SixDOFConstraint&>(*joint);
        c.SetTargetPositionCS(ToJolt(motors.position));
        c.SetTargetVelocityCS(ToJolt(motors.velocity));
        c.SetTargetOrientationCS(ToJolt(motors.orientation));
        c.SetTargetAngularVelocityCS(ToJolt(motors.angularVelocity));
        for (size_t i = 0; i < motors.axes.size(); ++i)
        {
            auto axis = static_cast<JPH::SixDOFConstraint::EAxis>(i);
            c.GetMotorSettings(axis) = settings[i];
            c.SetMotorState(axis, states[i]);
        }
        Impl().GetBodyInterface().ActivateConstraint(joint);
        return PhysicsStatus::Ok;
    }
} // namespace Foundation::Physics
