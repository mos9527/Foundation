#pragma once
#include <lua.hpp>
#include "Scene.hpp"

namespace Editor
{
    struct ScriptNode
    {
        Node node;
        Optional<GSLight> light;
    };

    struct GizmoLine
    {
        float3 a, b;
        uint32_t color;
    };

    namespace ScriptScene
    {
        // Read a declarative subtree in preorder. Parent indices refer to the staged edit.
        void ReadTree(lua_State* L, int spec, std::vector<ScriptNode>& nodes);
        void PushPosition(lua_State* L, float3 position);
        void PushTaggedNodes(lua_State* L, const SceneData& scene, const char* tag);
        void ReadPolyline(lua_State* L, std::vector<float3>& points, std::vector<GizmoLine>& lines);
    } // namespace ScriptScene
} // namespace Editor
