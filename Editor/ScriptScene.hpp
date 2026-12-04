#pragma once
#include <lua.hpp>
#include "Scene.hpp"

namespace Editor
{
    struct ScriptNode
    {
        Node node;
        Optional<GSLight> light;
        uint64_t lightID{};
    };

    struct GizmoLine
    {
        float3 a, b;
        uint32_t color;
    };

    // One inspector gesture, measured from the evaluated pose at the start of the drag.
    struct ScriptDistanceSlider
    {
        struct Target
        {
            int node;
            uint64_t id;
            float3 rest, animationOffset;
            glm::dvec3 localStep;
        };
        float minimum{}, maximum{}, distance{};
        uint64_t pivotID{};
        const char* disabled{};
        std::vector<Target> targets;
        void Measure(const SceneData& scene, int pivot, std::span<const int> nodes);
        bool Apply(SceneData& scene, float value) const;
    };

    namespace ScriptScene
    {
        // Read a declarative subtree in preorder. Parent indices refer to the staged edit.
        void ReadTree(lua_State* L, int spec, std::vector<ScriptNode>& nodes);
        void PushPosition(lua_State* L, float3 position);
        void PushNode(lua_State* L, const Node& node);
        void ReadPolyline(lua_State* L, std::vector<float3>& points, std::vector<GizmoLine>& lines);
    } // namespace ScriptScene
} // namespace Editor
