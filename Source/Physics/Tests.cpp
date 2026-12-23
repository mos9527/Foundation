#include "JoltPhysicsWorld.hpp"

#include <Core/Logging.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>
#include <Jolt/Skeleton/Skeleton.h>

namespace
{
    using namespace Foundation::Physics;
    constexpr auto Ok = PhysicsStatus::Ok;
    constexpr auto Invalid = PhysicsStatus::InvalidArgument;
    constexpr auto Stale = PhysicsStatus::InvalidHandle;
    constexpr float dt = 1.f / 60.f;

    void RigidBodies()
    {
        JoltPhysicsWorld world;
        PhysicsShapeHandle shape;
        CHECK(world.CreateShape({}, shape) == Ok);
        PhysicsBodyHandle body;
        PhysicsBodyProperties props{.mass = 2,
                                    .inertia = {1, 2, 3},
                                    .linearDamping = 0,
                                    .angularDamping = 0,
                                    .gravityFactor = 0,
                                    .continuous = true};
        CHECK(world.CreateBody({.shape = shape, .properties = props}, body) == Ok);
        auto id = world.GetBodyID(body);
        CHECK(world.GetBodyHandle(id) == body);
        CHECK(world.GetBodyProperties(body, props) == Ok);
        CHECK(props.continuous && props.mass == 2 && length(props.inertia - float3(1, 2, 3)) < 1.e-4f);
        CHECK(world.AddImpulse(body, {2, 0, 0}) == Ok);
        CHECK(world.AddAngularImpulse(body, {0, 2, 0}) == Ok);
        float3 v;
        CHECK(world.GetLinearVelocity(body, v) == Ok && v.x == 1);
        CHECK(world.GetAngularVelocity(body, v) == Ok && v.y == 1);
        CHECK(world.SetAngularVelocity(body, {0, 0, 0}) == Ok);
        CHECK(world.AddImpulse(body, {0, 2, 0}, {1, 0, 0}) == Ok);
        CHECK(world.GetAngularVelocity(body, v) == Ok && v.z > 0.6f);
        CHECK(world.ResetBody(body, {}) == Ok);
        CHECK(world.AddTorque(body, {0, 120, 0}) == Ok);
        CHECK(world.AddForce(body, {0, 120, 0}, {1, 0, 0}) == Ok);
        CHECK(world.Step(dt) == Ok);
        CHECK(world.GetAngularVelocity(body, v) == Ok && v.y > 0.9f && v.z > 0.6f);
        CHECK(world.GetLinearVelocity(body, v) == Ok && v.y > 0.9f);
        CHECK(world.SetBodyProperties(body, {.mass = -1}) == Invalid);
        CHECK(world.SetBodyProperties(body, {.inertia = {0, 1, 1}}) == Invalid);
        CHECK(world.SetBodyProperties(body,
                                      {.mass = 6,
                                       .friction = .7f,
                                       .restitution = .5f,
                                       .linearDamping = .3f,
                                       .angularDamping = .4f,
                                       .gravityFactor = .25f,
                                       .allowSleeping = false}) == Ok);
        CHECK(world.GetBodyProperties(body, props) == Ok && !props.continuous && !props.allowSleeping);
        CHECK(props.friction == .7f && props.restitution == .5f && props.linearDamping == .3f &&
              props.angularDamping == .4f && props.gravityFactor == .25f && props.mass == 6);
        bool active;
        CHECK(world.SetBodyActive(body, false) == Ok && world.IsBodyActive(body, active) == Ok && !active);
        CHECK(world.SetBodyActive(body, true) == Ok && world.IsBodyActive(body, active) == Ok && active);
        CHECK(world.MoveKinematic(body, {}, dt) == Invalid);
        CHECK(world.SetMotionType(body, PhysicsMotionType::Static) == Ok);
        CHECK(world.AddForce(body, {1, 0, 0}) == Invalid);
        CHECK(world.Impl().GetBodyInterface().GetObjectLayer(id) == kPhysicsLayerNonMoving);
        CHECK(world.SetMotionType(body, PhysicsMotionType::Kinematic) == Ok);
        CHECK(world.Impl().GetBodyInterface().GetObjectLayer(id) == kPhysicsLayerMoving);
        PhysicsMotionType type;
        CHECK(world.GetMotionType(body, type) == Ok && type == PhysicsMotionType::Kinematic);
        CHECK(world.MoveKinematic(body, {}, 0) == Invalid);
        CHECK(world.MoveKinematic(body, {{1, 0, 0}}, dt) == Ok);
        CHECK(world.Step(dt) == Ok);
        PhysicsBodyPose pose;
        CHECK(world.GetBodyPose(body, pose) == Ok && length(pose.position - float3(1, 0, 0)) < .0001f);
        CHECK(world.SetMotionType(body, PhysicsMotionType::Dynamic) == Ok);
        auto old = body;
        CHECK(world.DestroyBody(body) == Ok);
        CHECK(world.CreateBody({.shape = shape}, body) == Ok && old != body);
        CHECK(world.GetBodyID(old).IsInvalid() && !world.GetBodyHandle(id).IsValid());
        CHECK(world.SetAngularVelocity(old, {}) == Stale);
        CHECK(world.DestroyShape(shape) == Invalid);
    }

    void Constraints()
    {
        JoltPhysicsWorld world(nullptr, {.gravity = {0, 0, 0}});
        PhysicsShapeHandle shape;
        PhysicsBodyHandle a, b;
        CHECK(world.CreateShape({}, shape) == Ok);
        CHECK(world.CreateBody({.shape = shape, .properties = {.mass = 1}}, a) == Ok);
        CHECK(world.CreateBody({.shape = shape, .pose = {{2, 0, 0}}, .properties = {.mass = 1}}, b) == Ok);
        PhysicsConstraintHandle c;
        CHECK(world.CreateConstraint(a, a, PhysicsFixed{}, c) == Invalid && !c.IsValid());
        CHECK(world.CreateConstraint({}, {}, PhysicsFixed{}, c) == Invalid);
        CHECK(world.CreateConstraint(a, b, PhysicsHinge{.axis = {}}, c) == Invalid);
        CHECK(world.CreateConstraint(a, b, PhysicsDistance{.min = 2, .max = 1}, c) == Invalid);
        CHECK(world.CreateConstraint(a, b, PhysicsPath{}, c) == Invalid);
        PhysicsPathPoint path[] = {{{0, 0, 0}}, {{2, 0, 0}}};
        PhysicsSixDOF six;
        six.limits[0] = {0, 0};
        six.limits[4] = {-.3f, .4f};
        PhysicsConstraintDesc cases[] = {PhysicsFixed{},
                                         PhysicsPoint{{1, 0, 0}},
                                         PhysicsHinge{.min = -.5f, .max = .5f},
                                         PhysicsSlider{.min = -1, .max = 1},
                                         PhysicsDistance{{}, {2, 0, 0}, 2, 2, {4, 1}},
                                         PhysicsCone{.halfAngle = .4f},
                                         PhysicsSwingTwist{.normalHalfAngle = .2f, .planeHalfAngle = .3f},
                                         six,
                                         PhysicsGear{},
                                         PhysicsRackAndPinion{},
                                         PhysicsPulley{{}, {2, 0, 0}, {0, 2, 0}, {2, 2, 0}},
                                         PhysicsPath{path}};
        for (auto const& desc : cases)
        {
            CHECK(world.CreateConstraint(a, b, desc, c) == Ok);
            CHECK(world.GetConstraintCount() == 1 && world.IsConstraintValid(c));
            CHECK(world.SetConstraintEnabled(c, false) == Ok);
            bool enabled;
            CHECK(world.IsConstraintEnabled(c, enabled) == Ok && !enabled);
            CHECK(world.SetConstraintEnabled(c, true) == Ok);
            bool motor = std::holds_alternative<PhysicsHinge>(desc) || std::holds_alternative<PhysicsSlider>(desc) ||
                std::holds_alternative<PhysicsPath>(desc);
            CHECK(world.SetConstraintMotor(c, {.mode = PhysicsMotorMode::Position}) == (motor ? Ok : Invalid));
            CHECK(world.Step(dt) == Ok);
            CHECK(world.DestroyConstraint(c) == Ok && world.DestroyConstraint(c) == Stale);
        }
        auto old = c;
        CHECK(world.CreateConstraint({}, a, PhysicsHinge{}, c) == Ok);
        CHECK(!world.IsConstraintValid(old) && world.SetConstraintEnabled(old, true) == Stale);
        CHECK(world.SetConstraintMotor(c, {.mode = PhysicsMotorMode::Velocity, .velocity = 2, .maxForce = 100}) == Ok);
        CHECK(world.Step(dt) == Ok);
        float3 v;
        CHECK(world.GetAngularVelocity(a, v) == Ok && v.y > 1);
        CHECK(world.DestroyConstraint(c) == Ok);
        CHECK(world.ResetBody(a, {}) == Ok);
        CHECK(world.CreateConstraint(
                  {}, a, PhysicsSwingTwist{.normalHalfAngle = 1, .planeHalfAngle = 1, .twistMin = -1, .twistMax = 1},
                  c) == Ok);
        CHECK(world.SetSwingTwistMotors(
                  c, {.twist = {.mode = PhysicsMotorMode::Velocity}, .angularVelocity = {2, 0, 0}}) == Ok);
        CHECK(world.Step(dt) == Ok && world.GetAngularVelocity(a, v) == Ok && v.x > 1);
        CHECK(world.DestroyConstraint(c) == Ok);
        CHECK(world.ResetBody(a, {}) == Ok);
        CHECK(world.CreateConstraint({}, a, PhysicsSixDOF{}, c) == Ok);
        PhysicsSixDOFMotors drive;
        drive.axes[2].mode = PhysicsMotorMode::Velocity;
        drive.velocity.z = 2;
        CHECK(world.SetSixDOFMotors(c, drive) == Ok);
        CHECK(world.SetSwingTwistMotors(c, {}) == Invalid);
        CHECK(world.Step(dt) == Ok && world.GetLinearVelocity(a, v) == Ok && v.z > 1);
        JPH::PointConstraintSettings settings;
        PhysicsConstraintHandle native, remaining;
        CHECK(world.CreateConstraint(a, b, settings, native) == Ok);
        CHECK(world.CreateConstraint(b, {}, PhysicsFixed{}, remaining) == Ok);
        CHECK(world.DestroyBody(a) == Ok);
        CHECK(world.GetConstraintCount() == 1 && world.Impl().GetConstraints().size() == 1);
        CHECK(!world.IsConstraintValid(c) && !world.IsConstraintValid(native) && world.IsConstraintValid(remaining));
        CHECK(world.CreateConstraint(a, b, PhysicsFixed{}, c) == Stale);
        CHECK(world.AddImpulse(b, {10, 0, 0}) == Ok && world.Step(dt) == Ok);
        PhysicsBodyPose pose;
        CHECK(world.GetBodyPose(b, pose) == Ok && std::abs(pose.position.x - 2) < .001f);
    }

    void NativeObjects()
    {
        JoltPhysicsWorld world(nullptr, {.maxBodies = 5});
        world.EnableContactEvents();
        auto& system = world.Impl();
        auto& bodies = system.GetBodyInterface();
        PhysicsShapeHandle shape;
        PhysicsBodyHandle floor;
        CHECK(world.CreateShape({}, shape) == Ok);
        CHECK(world.CreateBody({.shape = shape, .motion = PhysicsMotionType::Static, .layer = kPhysicsLayerNonMoving},
                               floor) == Ok);
        JPH::Ref<JPH::RagdollSettings> rig = new JPH::RagdollSettings;
        rig->mSkeleton = new JPH::Skeleton;
        rig->mSkeleton->AddJoint("root", -1);
        rig->mSkeleton->AddJoint("child", 0);
        rig->mParts.resize(2);
        for (int i = 0; i < 2; ++i)
        {
            auto& part = rig->mParts[i];
            part.SetShape(world.GetShape(shape));
            part.mPosition = JPH::RVec3(0, 2.f + i, 0);
            part.mMotionType = JPH::EMotionType::Dynamic;
            part.mObjectLayer = kPhysicsLayerMoving;
        }
        auto* link = new JPH::PointConstraintSettings;
        link->mPoint1 = link->mPoint2 = JPH::RVec3(0, 2.5f, 0);
        rig->mParts[1].mToParent = link;
        rig->DisableParentChildCollisions();
        // A native object can use the same user data as a managed body.
        JPH::Ref<JPH::Ragdoll> doll = rig->CreateRagdoll(1, bodies.GetUserData(world.GetBodyID(floor)), &system);
        CHECK(doll != nullptr);
        doll->AddToPhysicsSystem(JPH::EActivation::Activate);
        CHECK(!world.GetBodyHandle(doll->GetBodyID(0)).IsValid());
        PhysicsRayHit hit;
        CHECK(world.RayCast({.origin = {0, 5, 0}, .direction = {0, -1, 0}}, hit) == Ok && hit.body == floor);

        JPH::Ref<JPH::SoftBodySharedSettings> cloth = new JPH::SoftBodySharedSettings;
        for (int z = 0; z < 2; ++z)
            for (int x = 0; x < 2; ++x)
                cloth->mVertices.emplace_back(JPH::Float3(float(x), 0, float(z)), JPH::Float3(0, 0, 0), float(z));
        cloth->AddFace({0, 2, 1});
        cloth->AddFace({1, 2, 3});
        JPH::SoftBodySharedSettings::VertexAttributes attributes;
        cloth->CreateConstraints(&attributes, 1);
        cloth->Optimize();
        JPH::SoftBodyCreationSettings settings(cloth, JPH::RVec3(5, 2, 0), JPH::Quat::sIdentity(), kPhysicsLayerMoving);
        settings.mUpdatePosition = false;
        auto sheet = bodies.CreateAndAddSoftBody(settings, JPH::EActivation::Activate);
        CHECK(!sheet.IsInvalid() && world.GetBodyCount() == 1 && system.GetNumBodies() == 4);
        PhysicsBodyHandle sensor, extra;
        CHECK(world.CreateBody({.shape = shape, .pose = {{.8f, 0, 0}}, .sensor = true}, sensor) == Ok);
        CHECK(world.CreateBody({.shape = shape}, extra) == PhysicsStatus::CapacityExceeded);
        JPH::RVec3 root;
        JPH::Mat44 joints[2];
        for (int frame = 0; frame < 40; ++frame)
        {
            CHECK(world.Step(dt) == Ok);
            doll->GetPose(root, joints);
            // The shared pivot must stay together even as the bodies rotate on impact.
            auto pivotA = joints[0] * JPH::Vec3(0, .5f, 0);
            auto pivotB = joints[1] * JPH::Vec3(0, -.5f, 0);
            CHECK_MSG((pivotA - pivotB).Length() < .01f, "Ragdoll pivot error {} on frame {}",
                      (pivotA - pivotB).Length(), frame);
        }
        CHECK_MSG(std::abs(root.GetY() - 1) < .1f, "Expected support from the managed floor, y = {}", root.GetY());
        auto events = world.TakeContacts();
        CHECK(!events.empty());
        for (auto const& e : events)
            CHECK((e.first == floor && e.second == sensor) || (e.first == sensor && e.second == floor));
        {
            JPH::BodyLockRead lock(system.GetBodyLockInterface(), sheet);
            CHECK(lock.Succeeded());
            auto* mp = static_cast<JPH::SoftBodyMotionProperties const*>(lock.GetBody().GetMotionProperties());
            CHECK_MSG(mp->GetVertex(0).mPosition.GetY() == 0 && mp->GetVertex(3).mPosition.GetY() < -.1f,
                      "pinned {} free {}", mp->GetVertex(0).mPosition.GetY(), mp->GetVertex(3).mPosition.GetY());
        }
        bodies.RemoveBody(sheet);
        bodies.DestroyBody(sheet);
        doll->RemoveFromPhysicsSystem();
        doll = nullptr;
        CHECK(system.GetNumBodies() == world.GetBodyCount());
    }
} // namespace

int main()
{
    RigidBodies();
    Constraints();
    NativeObjects();
    return 0;
}
