#include "ScriptScene.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Editor::ScriptScene
{
    namespace
    {
        // Read only the data supplied in a descriptor, keeping strings rooted in its table.
        int Field(lua_State* L, int table, const char* key)
        {
            lua_pushstring(L, key);
            return lua_rawget(L, table);
        }
        float Scalar(lua_State* L, int index)
        {
            luaL_checktype(L, index, LUA_TNUMBER);
            double n = lua_tonumber(L, index);
            if (!(std::abs(n) <= std::numeric_limits<float>::max()))
                luaL_error(L, "expected a finite coordinate or scalar");
            return float(n);
        }
        template <int N>
        glm::vec<N, float> VectorValue(lua_State* L, int index)
        {
            luaL_checktype(L, index, LUA_TTABLE);
            auto table = lua_absindex(L, index);
            if (lua_rawlen(L, table) != N)
                luaL_error(L, "expected %d vector components", N);
            glm::vec<N, float> v;
            for (int i = 0; i < N; ++i)
            {
                lua_rawgeti(L, table, i + 1);
                v[i] = Scalar(L, -1);
                lua_pop(L, 1);
            }
            return v;
        }
        float3 VectorField(lua_State* L, int table, const char* key, float3 fallback)
        {
            if (Field(L, table, key) != LUA_TNIL)
                fallback = VectorValue<3>(L, -1);
            lua_pop(L, 1);
            return fallback;
        }
        const char* StringField(lua_State* L, int table, const char* key, const char* fallback = nullptr)
        {
            if (Field(L, table, key) != LUA_TNIL || !fallback)
            {
                luaL_checktype(L, -1, LUA_TSTRING);
                size_t n;
                fallback = lua_tolstring(L, -1, &n);
                if (!n || std::strlen(fallback) != n)
                    luaL_error(L, "invalid '%s'", key);
            }
            lua_pop(L, 1);
            return fallback;
        }
        GSLight ReadLight(lua_State* L, int table)
        {
            luaL_checktype(L, table, LUA_TTABLE);
            const char* type = StringField(L, table, "type");
            constexpr const char* types[] = {"directional", "point", "spot", "disk", "rect"};
            auto it = std::find(std::begin(types), std::end(types), StringView(type));
            if (it == std::end(types))
                luaL_error(L, "unknown light type '%s'", type);
            SceneLight item{};
            item.light.flags = to_integer(GSLightFlagsBits::UseShadow);
            item.SetType(uint32_t(kGSLightTypeDirectional + (it - std::begin(types))));
            item.light.color = VectorField(L, table, "color", float3(1));
            if (glm::any(glm::lessThan(item.light.color, float3(0))))
                luaL_error(L, "negative light color");
            item.light.power = Field(L, table, "power") == LUA_TNIL ? 1.f : Scalar(L, -1);
            lua_pop(L, 1);
            if (item.light.power < 0)
                luaL_error(L, "negative light power");
            return item.light;
        }
        void ReadNode(lua_State* L, int spec, std::vector<ScriptNode>& nodes, int parent, int depth)
        {
            luaL_checkstack(L, 10, "node tree");
            luaL_checktype(L, spec, LUA_TTABLE);
            if (depth >= 128)
                luaL_error(L, "node tree is cyclic or exceeds 128 levels");
            const char* name = StringField(L, spec, "name");
            const char* tag = StringField(L, spec, "tag", "");
            Transform pose;
            pose.position = VectorField(L, spec, "position", float3(0));
            if (Field(L, spec, "aim_at") != LUA_TNIL)
            {
                auto delta = glm::dvec3(VectorValue<3>(L, -1)) - glm::dvec3(pose.position);
                if (glm::length(delta) == 0)
                    luaL_error(L, "aim_at must differ from position");
                float3 direction(glm::normalize(delta));
                float3 up = std::abs(direction.y) > .999f ? float3(0, 0, 1) : float3(0, 1, 0);
                pose.rotation = glm::quatLookAtRH(direction, up);
            }
            lua_pop(L, 1);
            bool hasLight = Field(L, spec, "light") != LUA_TNIL;
            GSLight light{};
            if (hasLight)
                light = ReadLight(L, lua_gettop(L));
            lua_pop(L, 1);
            int index = int(nodes.size());
            auto& created = nodes.emplace_back();
            created.node.name = name;
            created.node.tag = tag;
            created.node.parent = parent;
            created.node.rest = pose;
            if (hasLight)
                created.light = light;

            if (Field(L, spec, "children") != LUA_TNIL)
            {
                luaL_checktype(L, -1, LUA_TTABLE);
                size_t count = lua_rawlen(L, -1);
                for (size_t i = 1; i <= count; ++i)
                {
                    lua_rawgeti(L, -1, i);
                    ReadNode(L, lua_gettop(L), nodes, index, depth + 1);
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
        void PushNode(lua_State* L, const Node& node)
        {
            lua_createtable(L, 0, 4);
            lua_pushlstring(L, node.tag.data(), node.tag.size());
            lua_setfield(L, -2, "tag");
            lua_pushboolean(L, node.visible);
            lua_setfield(L, -2, "visible");
            PushPosition(L, float3(node.world[3]));
            lua_setfield(L, -2, "position");
            PushPosition(L, float3(node.OriginWorld()[3]));
            lua_setfield(L, -2, "pivot");
        }
    } // namespace

    void ReadTree(lua_State* L, int spec, std::vector<ScriptNode>& nodes) { ReadNode(L, spec, nodes, -1, 0); }

    void PushPosition(lua_State* L, float3 position)
    {
        lua_createtable(L, 3, 0);
        for (int i = 0; i < 3; ++i)
        {
            lua_pushnumber(L, position[i]);
            lua_rawseti(L, -2, i + 1);
        }
    }
    void PushTaggedNodes(lua_State* L, const SceneData& scene, const char* tag)
    {
        lua_newtable(L);
        int count = 0;
        for (int i : scene.order)
        {
            const auto& node = scene.nodes[i];
            if (node.tag != tag)
                continue;
            PushNode(L, node);
            if (node.parent >= 0)
            {
                PushNode(L, scene.nodes[node.parent]);
                lua_setfield(L, -2, "parent");
            }
            lua_rawseti(L, -2, ++count);
        }
    }
    void ReadPolyline(lua_State* L, std::vector<float3>& points, std::vector<GizmoLine>& lines)
    {
        luaL_checktype(L, 2, LUA_TTABLE);
        size_t count = lua_rawlen(L, 2);
        if (count < 2)
            luaL_error(L, "a polyline needs at least two points");
        auto color = VectorValue<4>(L, 3);
        if (glm::any(glm::lessThan(color, float4(0))) || glm::any(glm::greaterThan(color, float4(1))))
            luaL_error(L, "expected RGBA components in [0, 1]");
        uint32_t rgba = glm::packUnorm4x8(color);
        points.clear();
        for (size_t i = 1; i <= count; ++i)
        {
            lua_rawgeti(L, 2, i);
            points.push_back(VectorValue<3>(L, -1));
            lua_pop(L, 1);
        }
        for (size_t i = 1; i < points.size(); ++i)
            lines.push_back({points[i - 1], points[i], rgba});
    }
} // namespace Editor::ScriptScene
