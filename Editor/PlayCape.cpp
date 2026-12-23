#include "PlaySession.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>

namespace Editor
{
    using namespace Foundation::Physics;
    namespace
    {
        int CapeIndex(lua_State* L) { return *static_cast<int*>(luaL_checkudata(L, 1, "Foundation.Play.Cape")); }
        float3 XYZ(JPH::Vec3Arg p) { return {p.GetX(), p.GetY(), p.GetZ()}; }
        JPH::Vec3 Vec(float3 p) { return {p.x, p.y, p.z}; }

        // The skin is a rectangular lattice of sibling joints, from collar to hem.
        // Compute a tangent frame in the rig's local space to rotate normals with the folds.
        mat3 Frame(Vector<float3> const& points, int i, int width)
        {
            int x = i % width;
            float3 u = points[x == width - 1 ? i : i + 1] - points[x == 0 ? i : i - 1];
            float3 v = points[i < width ? i : i - width] - points[i + width >= int(points.size()) ? i : i + width];
            auto n = cross(u, v);
            if (dot(n, n) < 1.e-12f || dot(u, u) < 1.e-12f)
                return mat3(1);
            u = normalize(u);
            n = normalize(n);
            return {u, cross(n, u), n};
        }

        bool Rigid(mat4 const& m)
        {
            auto gram = transpose(mat3(m)) * mat3(m) - mat3(1);
            return determinant(mat3(m)) > 0 && std::isfinite(dot(m[3], m[3])) &&
                dot(gram[0], gram[0]) + dot(gram[1], gram[1]) + dot(gram[2], gram[2]) < 1.e-6f;
        }
    } // namespace

    struct PlaySession::Cape
    {
        JPH::BodyInterface* bodies{};
        JPH::BodyID id;
        int anchor{}, width{};
        float3 wind{}, previous{};
        bool reset{};
        Vector<int> joints{GLOBAL_ALLOC};
        Vector<float3> rest{GLOBAL_ALLOC}, local{GLOBAL_ALLOC};
        Vector<mat3> bind{GLOBAL_ALLOC};
        ~Cape()
        {
            if (!id.IsInvalid())
            {
                bodies->RemoveBody(id);
                bodies->DestroyBody(id);
            }
        }
    };

    int PlaySession::CreateCape(lua_State* L)
    {
        auto& host = Host(L);
        host.RequireUpdate(L);
        auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(L, 1)));
        auto columns = luaL_checkinteger(L, 2);
        if (!host.startingBehaviours || node == host.nodeIndices.end() || columns < 2 || columns > 64)
            return luaL_error(L, "Call cape(meshNode, columns) during start with a live node and 2 to 64 columns");
        bool ok;
        {
            String error;
            ok = host.AddCape(node->second, int(columns), error);
            if (!ok)
                lua_pushstring(L, error.c_str());
        }
        if (!ok)
            return lua_error(L);
        *static_cast<int*>(lua_newuserdatauv(L, sizeof(int), 0)) = int(host.capes.size() - 1);
        luaL_setmetatable(L, "Foundation.Play.Cape");
        return 1;
    }

    int PlaySession::CapeWind(lua_State* L)
    {
        auto& host = Host(L);
        host.RequireUpdate(L);
        float3 v{float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)), float(luaL_checknumber(L, 4))};
        if (!(dot(v, v) <= 2500.f))
            return luaL_error(L, "Expected a finite wind velocity up to 50 m/s");
        host.capes[CapeIndex(L)]->wind = v;
        return 0;
    }

    int PlaySession::ResetCape(lua_State* L)
    {
        auto& host = Host(L);
        host.RequireUpdate(L);
        host.capes[CapeIndex(L)]->reset = true;
        return 0;
    }

    bool PlaySession::AddCape(int node, int columns, String& error)
    {
        auto it =
            std::ranges::find_if(world.meshes, [&](auto const& mesh) { return mesh.node == node && mesh.skin >= 0; });
        if (it == world.meshes.end() || it->detached)
        {
            error = "Cape needs a skinned mesh node.";
            return false;
        }
        auto cape = ConstructShared<Cape>(GLOBAL_ALLOC);
        cape->joints = it->boundJoints.empty() ? world.skins[it->skin].joints : it->boundJoints;
        int count = int(cape->joints.size());
        if (count < columns * 2 || count % columns || count > 4096)
        {
            error = "Cape needs a rectangular joint grid with at least two rows and at most 4096 joints.";
            return false;
        }
        cape->anchor = world.nodes[cape->joints.front()].parent;
        cape->width = columns;
        auto invalid = [&]
        {
            error = "Cape requires unique sibling joints in a rigid frame, ordered left to right from collar to hem.";
            return false;
        };
        if (cape->anchor < 0 || !Rigid(world.nodes[cape->anchor].world))
            return invalid();
        auto const& frame = world.nodes[cape->anchor].world;
        cape->previous = float3(frame[3]);
        Vector<uint8_t> used(world.nodes.size(), 0, GLOBAL_ALLOC);
        for (auto const& other : capes)
            for (int joint : other->joints)
                used[joint] = 1;

        if (!physics)
            physics = ConstructUnique<JoltPhysicsWorld>(GLOBAL_ALLOC);
        JPH::Ref<JPH::SoftBodySharedSettings> cloth = new JPH::SoftBodySharedSettings;
        for (int i = 0; i < count; ++i)
        {
            int joint = cape->joints[i];
            auto const& n = world.nodes[joint];
            if (n.parent != cape->anchor || used[joint] || HasBody(joint) || !Rigid(n.pose.Matrix()))
                return invalid();
            used[joint] = 1;
            auto p = n.pose.position;
            cape->rest.push_back(p);
            auto offset = mat3(frame) * p;
            cloth->mVertices.emplace_back(JPH::Float3(offset.x, offset.y, offset.z), JPH::Float3(0, 0, 0),
                                          i < columns ? 0.f : float(count));
            if (i >= columns && i % columns)
            {
                uint32_t a = i - columns - 1, b = i - columns, c = i - 1, d = i;
                auto normal = [&](int x, int y, int z)
                { return cross(cape->rest[y] - cape->rest[x], cape->rest[z] - cape->rest[x]); };
                if (!(normal(a, c, b).z > 1.e-7f && normal(b, c, d).z > 1.e-7f))
                    return invalid();
                cloth->AddFace({a, c, b});
                cloth->AddFace({b, c, d});
            }
        }
        cape->local = cape->rest;
        for (int i = 0; i < count; ++i)
            cape->bind.push_back(transpose(Frame(cape->rest, i, columns)) *
                                 mat3_cast(world.nodes[cape->joints[i]].pose.rotation));

        JPH::SoftBodySharedSettings::VertexAttributes fabric(
            1.e-7f, 1.e-6f, 0.002f, JPH::SoftBodySharedSettings::ELRAType::EuclideanDistance, 1.06f);
        cloth->CreateConstraints(&fabric, 1, JPH::SoftBodySharedSettings::EBendType::Dihedral);
        cloth->Optimize();
        JPH::SoftBodyCreationSettings settings(cloth, JPH::RVec3(Vec(cape->previous)), JPH::Quat::sIdentity(),
                                               kPhysicsLayerMoving);
        settings.mNumIterations = 8;
        settings.mAllowSleeping = false;
        settings.mLinearDamping = 2.2f;
        settings.mVertexRadius = .018f;
        settings.mMaxLinearVelocity = 20;
        cape->bodies = &physics->Impl().GetBodyInterface();
        cape->id = cape->bodies->CreateAndAddSoftBody(settings, JPH::EActivation::Activate);
        if (cape->id.IsInvalid())
        {
            error = "Jolt could not allocate a cape.";
            return false;
        }
        capes.push_back(std::move(cape));
        return true;
    }

    bool PlaySession::UpdateCapes(bool beforeStep, String& error)
    {
        constexpr float dt = float(tickSeconds);
        for (auto& owner : capes)
        {
            auto& cape = *owner;
            auto const& frame = world.nodes[cape.anchor].world;
            if (!Rigid(frame))
            {
                error = "Cape anchor needs a rigid transform.";
                return false;
            }
            float3 origin(frame[3]);
            bool reset = cape.reset || distance(origin, cape.previous) > .75f;
            if (beforeStep && reset)
                cape.bodies->SetPosition(cape.id, JPH::RVec3(Vec(origin)), JPH::EActivation::Activate);
            JPH::BodyLockWrite lock(physics->Impl().GetBodyLockInterface(), cape.id);
            if (!lock.Succeeded())
            {
                error = "Lost the cape soft body.";
                return false;
            }
            auto& body = lock.GetBody();
            auto& mp = *static_cast<JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
            float3 offset = origin - XYZ(JPH::Vec3(body.GetCenterOfMassPosition()));
            mat3 axes(frame);
            for (int i = 0; i < int(cape.joints.size()); ++i)
            {
                auto& v = mp.GetVertex(i);
                auto target = offset + axes * cape.rest[i];
                if (beforeStep)
                {
                    if (reset)
                    {
                        v.mPosition = v.mPreviousPosition = Vec(target);
                        v.mVelocity = JPH::Vec3::sZero();
                    }
                    // Jolt integrates prescribed velocities for zero-inverse-mass particles.
                    if (i < cape.width)
                        v.mVelocity = (Vec(target) - v.mPosition) / dt;
                    else
                        v.mVelocity += Vec(cape.wind) * (2.2f * dt);
                    continue;
                }
                auto p = transpose(axes) * (XYZ(v.mPosition) - offset);
                if (!std::isfinite(dot(p, p)))
                {
                    error = "Non-finite cape position.";
                    return false;
                }
                // The local XY plane is a one-sided backstop attached to the wearer's shoulders.
                if (p.z < 0 && i >= cape.width)
                {
                    v.mPosition -= Vec(axes[2]) * p.z;
                    auto n = Vec(axes[2]);
                    v.mVelocity -= n * std::min(0.f, v.mVelocity.Dot(n));
                    p.z = 0;
                }
                cape.local[i] = p;
            }
            if (!beforeStep)
            {
                cape.previous = origin;
                cape.reset = false;
                for (int i = 0; i < int(cape.joints.size()); ++i)
                {
                    auto& pose = world.nodes[cape.joints[i]].pose;
                    pose.position = cape.local[i];
                    pose.rotation = normalize(quat_cast(Frame(cape.local, i, cape.width) * cape.bind[i]));
                }
            }
        }
        return true;
    }
} // namespace Editor
