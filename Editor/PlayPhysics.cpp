#include "PlaySession.hpp"
#include <cmath>

namespace Editor
{
    using namespace Foundation::Physics;
    namespace
    {
        constexpr char bodyType[] = "Foundation.Play.Body";

        bool ColliderTransform(mat4 const& matrix, bool sphere, Transform& pose)
        {
            // Jolt's primitives cannot represent a sheared box or an ellipsoid.
            float3 scale{length(float3(matrix[0])), length(float3(matrix[1])), length(float3(matrix[2]))};
            for (int i = 0; i < 3; ++i)
                if (!std::isfinite(scale[i]) || scale[i] < 1e-5f || !std::isfinite(matrix[3][i]))
                    return false;
            mat3 axes{float3(matrix[0]) / scale.x, float3(matrix[1]) / scale.y, float3(matrix[2]) / scale.z};
            if (std::abs(dot(axes[0], axes[1])) > 1e-4f || std::abs(dot(axes[1], axes[2])) > 1e-4f ||
                std::abs(dot(axes[2], axes[0])) > 1e-4f || determinant(axes) <= 0)
                return false;
            if (sphere && (std::abs(scale.x - scale.y) > 1e-4f * scale.x || std::abs(scale.x - scale.z) > 1e-4f * scale.x))
                return false;
            pose = {float3(matrix[3]), normalize(quat_cast(axes)), scale};
            return true;
        }

        int PushXYZ(lua_State* L, float3 v)
        {
            lua_pushnumber(L, v.x);
            lua_pushnumber(L, v.y);
            lua_pushnumber(L, v.z);
            return 3;
        }
    }

    void PlaySession::InstallPhysics(lua_State* L)
    {
        auto bind = [&](const char* name, lua_CFunction fn)
        {
            lua_pushvalue(L, 1);
            lua_pushcclosure(L, fn, 1);
            lua_setfield(L, -2, name);
        };
        bind("create_bodies", CreateBodies);
        luaL_newmetatable(L, bodyType);
        lua_newtable(L);
        bind("position", Position);
        bind("velocity", Velocity);
        bind("set_velocity", SetVelocity);
        bind("reset", ResetBody);
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, bodyType);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
    }

    bool PlaySession::AddBody(int i, bool sphere, PhysicsMotionType motion, bool sensor, float3 size,
                              std::string& error)
    {
        if (bodies.empty())
            bodies.resize(world.nodes.size());
        auto const& node = world.nodes[i];
        Transform t;
        if (bodies[i] || !ColliderTransform(node.world, sphere, t))
        {
            error = std::string(node.name.c_str()) +
                (bodies[i]    ? " already has a body"
                     : sphere ? " needs a uniformly scaled sphere without shear or reflection"
                              : " needs a finite box with nonzero extents and no shear or reflection");
            return false;
        }
        if (!physics)
            physics = std::make_unique<JoltPhysicsWorld>();
        Body b{.spawn = {t.position, t.rotation}, .scale = t.scale, .dynamic = motion == PhysicsMotionType::Dynamic};
        auto extents = .5f * t.scale * size;
        if (!std::isfinite(extents.x) || !std::isfinite(extents.y) || !std::isfinite(extents.z))
        {
            error = "Invalid collider dimensions on " + std::string(node.name.c_str());
            return false;
        }
        PhysicsShapeDesc shape{.type = sphere ? PhysicsShapeType::Sphere : PhysicsShapeType::Box,
                               .halfExtent = extents,
                               .radius = extents.x};
        PhysicsBodyDesc desc{.pose = b.spawn,
                             .motion = motion,
                             .layer =
                                 motion == PhysicsMotionType::Static ? kPhysicsLayerNonMoving : kPhysicsLayerMoving,
                             .activation = motion == PhysicsMotionType::Static ? PhysicsActivation::DontActivate
                                                                               : PhysicsActivation::Activate,
                             .sensor = sensor};
        if (physics->CreateShape(shape, b.shape) == PhysicsStatus::Ok)
        {
            desc.shape = b.shape;
            if (physics->CreateBody(desc, b.handle) == PhysicsStatus::Ok)
            {
                bodies[i] = b;
                simulated.resize(world.nodes.size());
                simulated[i] = 1;
                if (bodyNodes.size() <= b.handle.index)
                    bodyNodes.resize(size_t(b.handle.index) + 1, -1);
                bodyNodes[b.handle.index] = i;
                return true;
            }
            (void)physics->DestroyShape(b.shape);
        }
        error = "Could not create collider for " + std::string(node.name.c_str());
        return false;
    }

    bool PlaySession::AddBodies(std::string_view tag, bool sphere, bool dynamic, std::string& error)
    {
        std::vector<int> added;
        for (int i : world.order)
        {
            if (world.nodes[i].tag.c_str() != tag)
                continue;
            if (!AddBody(i, sphere, dynamic ? PhysicsMotionType::Dynamic : PhysicsMotionType::Static, false, float3(1),
                         error))
            {
                for (int j : added)
                {
                    (void)physics->DestroyBody(bodies[j]->handle);
                    (void)physics->DestroyShape(bodies[j]->shape);
                    bodyNodes[bodies[j]->handle.index] = -1;
                    bodies[j].reset();
                    simulated[j] = 0;
                }
                return false;
            }
            added.push_back(i);
        }
        return true;
    }

    int PlaySession::NodeBody(lua_State* L)
    {
        auto& host = Host(L);
        auto node = host.nodeIndices.find(uint64_t(luaL_checkinteger(L, 1)));
        if (node == host.nodeIndices.end() || !host.HasBody(node->second))
            return 0;
        *static_cast<int*>(lua_newuserdatauv(L, sizeof(int), 0)) = node->second;
        luaL_setmetatable(L, bodyType);
        return 1;
    }

    int PlaySession::CreateBodies(lua_State* L)
    {
        Host(L).RequireUpdate(L);
        auto& host = Host(L);
        const char* tag = luaL_checkstring(L, 1);
        static constexpr const char* shapes[] = {"box", "sphere", nullptr};
        static constexpr const char* motions[] = {"static", "dynamic", nullptr};
        bool sphere = luaL_checkoption(L, 2, nullptr, shapes) == 1;
        bool dynamic = luaL_checkoption(L, 3, nullptr, motions) == 1;
        if (!host.loadingRuntime || !*tag)
            return luaL_error(L, "Create tagged bodies at startup");
        bool ok;
        {
            std::string error;
            ok = host.AddBodies(tag, sphere, dynamic, error);
            if (!ok)
                lua_pushstring(L, error.c_str());
        }
        if (!ok)
            return lua_error(L);
        lua_newtable(L);
        int count = 0;
        for (int i : host.world.order)
            if (host.world.nodes[i].tag == tag)
            {
                *static_cast<int*>(lua_newuserdatauv(L, sizeof(int), 0)) = i;
                luaL_setmetatable(L, bodyType);
                lua_rawseti(L, -2, ++count);
            }
        return 1;
    }

    PlaySession::Body& PlaySession::CheckBody(lua_State* L, bool dynamicOnly)
    {
        int index = *static_cast<int*>(luaL_checkudata(L, 1, bodyType));
        auto& b = *bodies[index];
        if (dynamicOnly && !b.dynamic)
            luaL_error(L, "Expected a dynamic body");
        return b;
    }

    int PlaySession::Position(lua_State* L)
    {
        auto& host = Host(L);
        auto& b = host.CheckBody(L);
        PhysicsBodyPose pose;
        if (host.physics->GetBodyPose(b.handle, pose) != PhysicsStatus::Ok)
            return luaL_error(L, "Could not read body position");
        return PushXYZ(L, pose.position);
    }

    int PlaySession::Velocity(lua_State* L)
    {
        auto& host = Host(L);
        auto& b = host.CheckBody(L);
        float3 v;
        if (host.physics->GetLinearVelocity(b.handle, v) != PhysicsStatus::Ok)
            return luaL_error(L, "Could not read body velocity");
        return PushXYZ(L, v);
    }

    int PlaySession::SetVelocity(lua_State* L)
    {
        Host(L).RequireUpdate(L);
        auto& host = Host(L);
        auto& b = host.CheckBody(L, true);
        float3 v;
        for (int i = 0; i < 3; ++i)
        {
            double value = luaL_checknumber(L, 2 + i);
            if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                return luaL_error(L, "Expected finite velocity");
            v[i] = float(value);
        }
        if (host.physics->SetLinearVelocity(b.handle, v) != PhysicsStatus::Ok)
            return luaL_error(L, "Could not set body velocity");
        return 0;
    }

    int PlaySession::ResetBody(lua_State* L)
    {
        Host(L).RequireUpdate(L);
        auto& host = Host(L);
        auto& b = host.CheckBody(L, true);
        if (host.physics->ResetBody(b.handle, b.spawn) != PhysicsStatus::Ok)
            return luaL_error(L, "Could not reset body");
        return 0;
    }

    bool PlaySession::SetBodyPose(int node, PhysicsBodyPose const& pose, std::string& error)
    {
        if (!HasBody(node) || !std::isfinite(dot(pose.position, pose.position)) ||
            !std::isfinite(dot(pose.rotation, pose.rotation)) || dot(pose.rotation, pose.rotation) < 1e-12f)
        {
            error = "Expected a live collider and a finite Play pose.";
            return false;
        }
        auto activation = bodies[node]->dynamic ? PhysicsActivation::Activate : PhysicsActivation::DontActivate;
        if (physics->SetBodyPose(bodies[node]->handle, {pose.position, normalize(pose.rotation)}, activation) != PhysicsStatus::Ok)
        {
            error = "Could not move the Play collider.";
            return false;
        }
        return PublishTransforms(error);
    }

    bool PlaySession::PublishTransforms(std::string& error)
    {
        for (int i : world.order)
        {
            auto& node = world.nodes[i];
            mat4 transform;
            if (HasBody(i))
            {
                auto const& b = bodies[i];
                PhysicsBodyPose pose;
                if (physics->GetBodyPose(b->handle, pose) != PhysicsStatus::Ok)
                {
                    error = "Could not read the simulated pose for " + std::string(node.name.c_str());
                    return false;
                }
                transform = Transform{pose.position, pose.rotation, b->scale}.Matrix();
            }
            else
                transform = node.parent < 0 ? node.pose.Matrix() : world.nodes[node.parent].world * node.pose.Matrix();
            needsPublish |= transform != node.world;
            node.world = transform;
        }
        return true;
    }
} // namespace Editor
