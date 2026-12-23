# Foundation physics

Link `Foundation_Physics` and include `<Physics/JoltPhysicsWorld.hpp>` for the handle API. Each world owns its shapes, bodies and constraints. Handles are local to the world that created them. Check each returned `PhysicsStatus` and use `IsBodyValid` or `IsConstraintValid` to test a stored handle after deletion.

## Bodies and joints

Distances use metres, time uses seconds, angles use radians. Body positions, force application points and joint anchors are in world space. Path points are local to the first body. Provide perpendicular axes for frames. The initial pose sets the zero angle or displacement for a hinge or slider.

```cpp
using namespace Foundation::Physics;

PhysicsStatus AttachDoor(JoltPhysicsWorld& world, PhysicsBodyHandle door,
                         float3 pivot, PhysicsConstraintHandle& hinge)
{
    auto status = world.CreateConstraint({}, door,
        PhysicsHinge{.anchor = pivot, .axis = {0, 1, 0}, .min = 0, .max = 1.57f}, hinge);
    if (status != PhysicsStatus::Ok)
        return status;
    return world.SetConstraintMotor(hinge, {.mode = PhysicsMotorMode::Position,
                                            .position = 1.2f, .maxForce = 30.f});
}
```

An empty endpoint attaches the joint to the world. Destroying a body removes every managed constraint attached to it. A shape stays in use until its last managed body is destroyed. A gear needs two hinges and a rack and pinion needs a hinge and a slider. Supply the supporting joints separately. Use Jolt's `SetConstraints` for the optional position correction and keep those references valid for the coupling's lifetime.

`GetBodyProperties` returns the effective mass and local diagonal inertia. `SetBodyProperties` replaces all properties. To change mass and recompute inertia for that mass, set `inertia = {}` before writing back. A zero mass requests the shape's default density. Set `continuous` to enable linear cast CCD.

## Native clients

Link `Foundation_PhysicsNative` for the Jolt include paths and matching compile definitions. Include `<Jolt/Jolt.h>` before other Jolt headers. Call `world.Impl().GetBodyInterface()` to work with `world.GetBodyID(handle)`. Call `world.GetConstraint(handle)` for a borrowed pointer. The overload accepting `JPH::TwoBodyConstraintSettings` keeps creation and cleanup under the same handle API.

- Keep mutations between calls to `world.Step`. Use Jolt body locks for direct body access and release them before calling locking interfaces.
- Leave managed objects registered with the world. Remove native-only constraints before destroying their endpoints. Remove and release native ragdolls and destroy native soft bodies before the world goes away.
- Use the two Foundation object layers. Native bodies share the same simulation, collision space and capacity. Handle counts, ray hits and contact events cover managed objects only. Use Jolt queries for all bodies. Installing another Jolt contact listener replaces the Foundation listener.
- See [Tests.cpp](Tests.cpp) for a native ragdoll and a pinned cloth patch sharing a world with managed rigid bodies. Run the `PhysicsWorld` CTest with `FOUNDATION_WITH_TESTS=ON`.
