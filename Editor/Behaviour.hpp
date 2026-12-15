#pragma once
#include <Scripting/Package.hpp>
#include "ProjectLibrary.hpp"

namespace Editor
{
    inline bool IsCollider(StringView type) { return type == "BoxCollider" || type == "SphereCollider"; }
    inline constexpr char const* physicsComponents[]{"BoxCollider", "SphereCollider", "RigidBody"};
    ScriptComponent PhysicsComponent(StringView type);
    bool DescribeBehaviour(String const& name, String const& source, ScriptComponent& component, String& error,
                           std::span<const ScriptModule> modules = {});
    bool InstallModules(lua_State* L, std::span<const ScriptModule> modules, std::string& error);
    bool MakeBehaviour(ProjectLibrary& library, String const& id, ScriptComponent& component, String& error);
    // Leaves the returned prototype table on the stack.
    bool LoadPrototype(Foundation::Scripting::Package& vm, String const& name, String const& source,
                       std::string& error);
} // namespace Editor
