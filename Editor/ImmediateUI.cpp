#include "ImmediateUI.hpp"
#include "PlaySession.hpp"
#include "Shaders/CameraProjection.h"
#include <cmath>
#include <cstring>
#include <imgui_internal.h>
#include "AssetDrag.hpp"
#include "ProjectLibrary.hpp"
#include "ScriptPackage.hpp"
#include "Style.hpp"

namespace Editor
{
    namespace
    {
        constexpr char panelType[] = "foundation.editor.ui.panel", canvasType[] = "foundation.editor.ui.canvas",
                       textureType[] = "foundation.editor.ui.texture";
        struct Handle
        {
            ImmediateUI* owner;
            uint64_t token;
        };

        void HandleFor(lua_State* L, const char* type, ImmediateUI& ui, uint64_t token)
        {
            auto* h = static_cast<Handle*>(lua_newuserdatauv(L, sizeof(Handle), 0));
            *h = {&ui, token};
            luaL_setmetatable(L, type);
        }

        ImmediateUI& Active(lua_State* L, const char* type)
        {
            auto& h = *static_cast<Handle*>(luaL_checkudata(L, 1, type));
            auto& ui = *h.owner;
            if ((!ui.context && !ui.gameFrame) || h.token != (type == canvasType ? ui.canvas : ui.epoch))
                luaL_error(L, "expired UI handle");
            if (type == panelType && ui.canvas)
                luaL_error(L, "layout controls are unavailable inside a canvas");
            return ui;
        }

        const char* Label(lua_State* L, int i)
        {
            size_t n;
            auto* value = luaL_checklstring(L, i, &n);
            luaL_argcheck(L, n && std::strlen(value) == n, i, "expected a nonempty label");
            return value;
        }

        float Number(lua_State* L, int i)
        {
            float v = float(luaL_checknumber(L, i));
            luaL_argcheck(L, std::isfinite(v), i, "expected a finite number");
            return v;
        }

        float Coord(lua_State* L, int i)
        {
            float v = Number(L, i);
            luaL_argcheck(L, std::abs(v) <= 1e7f, i, "coordinate out of range");
            return v;
        }

        float Size(lua_State* L, int i, float fallback)
        {
            if (lua_isnoneornil(L, i))
                return fallback;
            float v = Number(L, i);
            luaL_argcheck(L, v >= 0 && v <= 65536, i, "invalid size");
            return v;
        }

        ImU32 Color(lua_State* L, int i)
        {
            if (lua_isnoneornil(L, i))
                return ImGui::GetColorU32(ImGuiCol_Text);
            if (lua_type(L, i) == LUA_TSTRING)
            {
                const char* name = Label(L, i);
                for (int j = 0; j < ImGuiCol_COUNT; ++j)
                    if (!std::strcmp(name, ImGui::GetStyleColorName(j)))
                        return ImGui::GetColorU32(j);
                luaL_argerror(L, i, "unknown theme color");
            }
            luaL_checktype(L, i, LUA_TTABLE);
            float color[4];
            for (int j = 0; j < 4; ++j)
            {
                lua_rawgeti(L, i, j + 1);
                float f = j == 3 && lua_isnil(L, -1) ? 1.f : Number(L, -1);
                luaL_argcheck(L, f >= 0 && f <= 1, i, "expected RGB or RGBA in [0, 1]");
                color[j] = f;
                lua_pop(L, 1);
            }
            return ImGui::GetColorU32(ImVec4(color[0], color[1], color[2], color[3]));
        }

        void Place(ImmediateUI& ui)
        {
            if (ui.row && ui.sameLine)
                ImGui::SameLine();
            ui.sameLine = ui.row;
        }

        int Pair(lua_State* L, float x, float y)
        {
            lua_pushnumber(L, x);
            lua_pushnumber(L, y);
            return 2;
        }

        int Available(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto size = ImGui::GetContentRegionAvail();
            return Pair(L, size.x / ui.scale, size.y / ui.scale);
        }

        int Text(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            const char* s = luaL_checkstring(L, 2);
            Place(ui);
            ImGui::TextUnformatted(s);
            return 0;
        }

        int SameLine(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            if (ui.row)
                return luaL_error(L, "row already lays out widgets horizontally");
            ImGui::SameLine();
            return 0;
        }

        int Separator(lua_State* L)
        {
            Active(L, panelType);
            ImGui::Separator();
            return 0;
        }

        int Button(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto* label = Label(L, 2);
            float width = Size(L, 3, 0);
            Place(ui);
            bool selected = lua_toboolean(L, 4);
            if (selected)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
            bool clicked = ImGui::Button(label, {width * ui.scale, 0});
            if (selected)
                ImGui::PopStyleColor();
            lua_pushboolean(L, clicked);
            return 1;
        }

        int MenuBar(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            luaL_checktype(L, 2, LUA_TFUNCTION);
            if (ui.row || GImGui->CurrentWindow->DC.MenuBarAppending)
                return luaL_error(L, "menu bar must be at panel level");
            lua_pushvalue(L, 2);
            if (!ImGui::BeginMenuBar())
                return 0;
            int status = lua_pcall(L, 0, 0, 0);
            ImGui::EndMenuBar();
            return status == LUA_OK ? 0 : lua_error(L);
        }

        int Header(lua_State* L)
        {
            Active(L, panelType);
            auto* label = Label(L, 2);
            if (lua_toboolean(L, 3))
                ImGui::SetNextItemOpen(true);
            lua_pushboolean(L, ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen));
            return 1;
        }

        int Selectable(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto* label = Label(L, 2);
            float width = Size(L, 4, 0);
            Place(ui);
            lua_pushboolean(L, ImGui::Selectable(label, lua_toboolean(L, 3), 0, {width * ui.scale, 0}));
            return 1;
        }

        bool Eyedropper(bool active, float size)
        {
            if (active)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
            bool clicked = ImGui::Button("##eyedropper", {size, size});
            if (active)
                ImGui::PopStyleColor();
            ImVec2 a = ImGui::GetItemRectMin();
            auto p = [&](float x, float y) { return ImVec2(a.x + size * x, a.y + size * y); };
            auto* draw = ImGui::GetWindowDrawList();
            auto ink = ImGui::GetColorU32(active ? ImGuiCol_CheckMark : ImGuiCol_Text);
            float stroke = size * .068f;
            draw->AddCircleFilled(p(.74f, .26f), size * .108f, ink);
            draw->AddLine(p(.74f, .26f), p(.55f, .45f), ink, size * .18f);
            draw->AddLine(p(.41f, .3f), p(.70f, .59f), ink, stroke);
            draw->AddLine(p(.50f, .40f), p(.22f, .68f), ink, stroke);
            draw->AddLine(p(.60f, .50f), p(.32f, .78f), ink, stroke);
            draw->AddLine(p(.22f, .66f), p(.18f, .82f), ink, stroke);
            draw->AddLine(p(.17f, .82f), p(.34f, .78f), ink, stroke);
            ImGui::SetItemTooltip("%s", active ? "Cancel picking (Esc)" : "Pick an object in a viewport");
            return clicked;
        }

        int ObjectField(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            const auto& ctx = *ui.context;
            auto* picker = ctx.objectPicker;
            if (!picker)
                return luaL_error(L, "object picker unavailable");
            auto* label = Label(L, 2);
            uint64_t current = uint64_t(luaL_optinteger(L, 3, 0));
            const char* none = nullptr;
            float width = 0;
            bool restricted = false;
            ui.choices.clear();
            // Parse before opening any ImGui scopes. Only document IDs survive a callback.
            if (!lua_isnoneornil(L, 4))
            {
                luaL_checktype(L, 4, LUA_TTABLE);
                lua_getfield(L, 4, "width");
                width = Size(L, -1, 0);
                lua_getfield(L, 4, "none");
                if (!lua_isnil(L, -1))
                    none = Label(L, -1);
                lua_getfield(L, 4, "candidates");
                restricted = !lua_isnil(L, -1);
                if (restricted)
                {
                    luaL_checktype(L, -1, LUA_TTABLE);
                    size_t count = lua_rawlen(L, -1);
                    for (size_t i = 1; i <= count; ++i)
                    {
                        lua_rawgeti(L, -1, i);
                        if (lua_istable(L, -1))
                        {
                            lua_pushliteral(L, "id");
                            lua_rawget(L, -2);
                            lua_remove(L, -2);
                        }
                        auto id = luaL_checkinteger(L, -1);
                        luaL_argcheck(L, id != 0, 4, "expected nonzero node IDs");
                        ui.choices.insert(uint64_t(id));
                        lua_pop(L, 1);
                    }
                }
            }
            Place(ui);
            auto value = picker->Draw(ctx, label, current, none, width, restricted ? &ui.choices : nullptr);
            if (picker->Active() && picker->field == ImGui::GetID(label))
                ui.pickerTicket = picker->ticket;
            lua_pushinteger(L, lua_Integer(value));
            lua_pushboolean(L, value != current);
            return 2;
        }

        int Combo(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto* label = Label(L, 2);
            luaL_checktype(L, 3, LUA_TTABLE);
            int count = int(lua_rawlen(L, 3));
            int selected = int(luaL_checkinteger(L, 4));
            luaL_argcheck(L, selected >= 1 && selected <= count, 4, "expected a valid choice");
            float width = Size(L, 5, 0);
            // Validate before entering an ImGui scope. Lua errors must leave the window stack balanced.
            for (int i = 1; i <= count; ++i)
            {
                lua_rawgeti(L, 3, i);
                luaL_checktype(L, -1, LUA_TSTRING);
                Label(L, -1);
                lua_pop(L, 1);
            }
            Place(ui);
            if (width)
                ImGui::SetNextItemWidth(width * ui.scale);
            lua_rawgeti(L, 3, selected);
            bool open = ImGui::BeginCombo(label, lua_tostring(L, -1));
            lua_pop(L, 1);
            int result = selected;
            if (open)
            {
                for (int i = 1; i <= count; ++i)
                {
                    ImGui::PushID(i);
                    lua_rawgeti(L, 3, i);
                    if (ImGui::Selectable(lua_tostring(L, -1), i == selected))
                        result = i;
                    if (i == selected)
                        ImGui::SetItemDefaultFocus();
                    lua_pop(L, 1);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            lua_pushinteger(L, result);
            lua_pushboolean(L, result != selected);
            return 2;
        }

        int InputText(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto* label = Label(L, 2);
            size_t length;
            auto* value = luaL_checklstring(L, 3, &length);
            char buffer[256]{};
            std::memcpy(buffer, value, std::min(length, sizeof(buffer) - 1));
            Place(ui);
            bool changed = ImGui::InputText(label, buffer, sizeof(buffer));
            lua_pushstring(L, changed ? buffer : value);
            lua_pushboolean(L, changed);
            return 2;
        }

        int Checkbox(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto* label = Label(L, 2);
            luaL_checktype(L, 3, LUA_TBOOLEAN);
            bool value = lua_toboolean(L, 3);
            Place(ui);
            bool changed = ImGui::Checkbox(label, &value);
            lua_pushboolean(L, value);
            lua_pushboolean(L, changed);
            return 2;
        }

        template <bool slider>
        int Numeric(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            auto* label = Label(L, 2);
            float value = Number(L, 3);
            float speed = slider ? 0 : Size(L, 4, 1);
            int first = slider ? 4 : 5;
            bool bounded = slider || !lua_isnoneornil(L, first) || !lua_isnoneornil(L, first + 1);
            float min = bounded ? Number(L, first) : 0, max = bounded ? Number(L, first + 1) : 0;
            luaL_argcheck(L,
                          !bounded ||
                              (min < max && std::isfinite(max - min) && std::abs(min) <= FLT_MAX / 2 &&
                               std::abs(max) <= FLT_MAX / 2),
                          first, "invalid numeric range");
            float width = Size(L, first + 2, 0);
            const char* format = lua_toboolean(L, first + 3) ? "%.0f" : "%.3f";
            Place(ui);
            if (width)
                ImGui::SetNextItemWidth(width * ui.scale);
            bool changed = slider
                ? ImGui::SliderFloat(label, &value, min, max, format, ImGuiSliderFlags_AlwaysClamp)
                : ImGui::DragFloat(label, &value, speed, min, max, format, bounded ? ImGuiSliderFlags_AlwaysClamp : 0);
            lua_pushnumber(L, value);
            lua_pushboolean(L, changed);
            lua_pushboolean(L, ImGui::IsItemActivated());
            lua_pushboolean(L, ImGui::IsItemDeactivated());
            return 4;
        }

        // Never rely on a Lua caller to balance ImGui stacks, including after a caught error.
        int Row(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            if (ui.row)
                return luaL_error(L, "nested rows are unsupported");
            luaL_checktype(L, 2, LUA_TFUNCTION);
            lua_pushvalue(L, 2);
            ui.row = true;
            ui.sameLine = false;
            ImGui::BeginGroup();
            int status = lua_pcall(L, 0, 0, 0);
            ImGui::EndGroup();
            ui.row = ui.sameLine = false;
            return status == LUA_OK ? 0 : lua_error(L);
        }

        template <bool disabled>
        int Scope(lua_State* L)
        {
            Active(L, panelType);
            luaL_checktype(L, 3, LUA_TFUNCTION);
            const char* id = disabled ? nullptr : Label(L, 2);
            lua_pushvalue(L, 3);
            if (disabled)
                ImGui::BeginDisabled(lua_toboolean(L, 2));
            else
                ImGui::PushID(id);
            int status = lua_pcall(L, 0, 0, 0);
            if (disabled)
                ImGui::EndDisabled();
            else
                ImGui::PopID();
            return status == LUA_OK ? 0 : lua_error(L);
        }

        int Texture(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            if (std::strcmp(Label(L, 2), "scene_icons") || !ui.context->iconAtlas)
                return 0;
            HandleFor(L, textureType, ui, ui.epoch);
            return 1;
        }

        ImVec2 Point(lua_State* L, const ImmediateUI& ui, int i)
        {
            return {ui.x + Coord(L, i) * ui.scale, ui.y + Coord(L, i + 1) * ui.scale};
        }

        ImRect Bounds(lua_State* L, const ImmediateUI& ui, int i)
        {
            auto p = Point(L, ui, i);
            float w = Coord(L, i + 2), h = Coord(L, i + 3);
            luaL_argcheck(L, w >= 0 && h >= 0, i, "invalid rectangle");
            return {p, {p.x + w * ui.scale, p.y + h * ui.scale}};
        }

        int CanvasSize(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            return ui.gameFrame ? Pair(L, ui.width / ui.scale, ui.height / ui.scale) : Pair(L, ui.width, ui.height);
        }

        int Measure(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto size = ImGui::CalcTextSize(luaL_checkstring(L, 2));
            return Pair(L, size.x / ui.scale, size.y / ui.scale);
        }

        template <bool centered>
        int DrawText(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto p = Point(L, ui, 2);
            auto* s = luaL_checkstring(L, 4);
            if (centered)
                p.x -= ImGui::CalcTextSize(s).x * .5f;
            ImGui::GetWindowDrawList()->AddText(p, Color(L, 5), s);
            return 0;
        }

        int Line(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            ImGui::GetWindowDrawList()->AddLine(Point(L, ui, 2), Point(L, ui, 4), Color(L, 6),
                                                Size(L, 7, 1) * ui.scale);
            return 0;
        }

        template <bool filled>
        int Rect(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto box = Bounds(L, ui, 2);
            auto color = Color(L, 6);
            float radius = Size(L, 7, 0) * ui.scale;
            auto* draw = ImGui::GetWindowDrawList();
            if (filled)
                draw->AddRectFilled(box.Min, box.Max, color, radius);
            else
                draw->AddRect(box.Min, box.Max, color, radius, 0, Size(L, 8, 1) * ui.scale);
            return 0;
        }

        int Triangle(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            ImGui::GetWindowDrawList()->AddTriangleFilled(Point(L, ui, 2), Point(L, ui, 4), Point(L, ui, 6),
                                                          Color(L, 8));
            return 0;
        }

        int Circle(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            ImGui::GetWindowDrawList()->AddCircleFilled(Point(L, ui, 2), Size(L, 4, 1) * ui.scale, Color(L, 5));
            return 0;
        }

        int OutlineCircle(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            ImGui::GetWindowDrawList()->AddCircle(Point(L, ui, 2), Size(L, 4, 1) * ui.scale, Color(L, 5), 0,
                                                  Size(L, 6, 1) * ui.scale);
            return 0;
        }

        float3 WorldPoint(lua_State* L, int index)
        {
            return {Coord(L, index), Coord(L, index + 1), Coord(L, index + 2)};
        }

        int WorldToScreen(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto& frame = *ui.gameFrame;
            float3 p(frame.view * float4(WorldPoint(L, 2), 1));
            float2 ndc;
            if (IsMatrixProjection(frame.lens))
            {
                auto q = frame.projection * float4(p, 1);
                if (q.w <= 0 || q.z < 0 || q.z > q.w)
                    return 0;
                ndc = float2(q) / q.w;
            }
            else
            {
                if (length(p) <= frame.nearClip)
                    return 0;
                float2 tanHalf{1 / frame.projection[0][0], 1 / frame.projection[1][1]};
                ndc = ProjectLensDirection(normalize(p), frame.lens, tanHalf, frame.aspect);
            }
            if (!(std::abs(ndc.x) <= 1 && std::abs(ndc.y) <= 1))
                return 0;
            return Pair(L, (.5f + .5f * ndc.x) * ui.width / ui.scale, (.5f - .5f * ndc.y) * ui.height / ui.scale);
        }

        enum class Shape { Line, Polyline, Box, Sphere };
        template <Shape shape>
        int Wire(lua_State* L)
        {
            auto& lines = Active(L, canvasType).gameFrame->lines;
            constexpr int ink = shape == Shape::Polyline ? 3 : shape == Shape::Sphere ? 6 : 8;
            auto color = Color(L, ink);
            if (!lua_isnoneornil(L, ink + 1))
                luaL_checktype(L, ink + 1, LUA_TBOOLEAN);
            bool depth = lua_isnoneornil(L, ink + 1) || lua_toboolean(L, ink + 1);
            auto line = [&](float3 a, float3 b) { lines.push_back({a, b, color, depth}); };
            if constexpr (shape == Shape::Polyline)
            {
                luaL_checktype(L, 2, LUA_TTABLE);
                auto count = lua_rawlen(L, 2);
                luaL_argcheck(L, count >= 2 && count <= 65536, 2, "expected 2 to 65536 points");
                auto point = [&](size_t i)
                {
                    lua_rawgeti(L, 2, i);
                    luaL_checktype(L, -1, LUA_TTABLE);
                    for (int j = 1; j <= 3; ++j)
                        lua_rawgeti(L, -j, j);
                    auto p = WorldPoint(L, -3);
                    lua_pop(L, 4);
                    return p;
                };
                // Validate before emitting so even a caught Lua error cannot leave a partial wire.
                for (size_t i = 1; i <= count; ++i)
                    point(i);
                auto a = point(1);
                for (size_t i = 2; i <= count; ++i)
                {
                    auto b = point(i);
                    line(a, b);
                    a = b;
                }
            }
            else if constexpr (shape == Shape::Line)
                line(WorldPoint(L, 2), WorldPoint(L, 5));
            else if constexpr (shape == Shape::Box)
            {
                auto center = WorldPoint(L, 2), size = WorldPoint(L, 5);
                luaL_argcheck(L, glm::all(glm::greaterThanEqual(size, float3(0))), 5, "expected nonnegative size");
                float3 corners[8];
                for (int i = 0; i < 8; ++i)
                {
                    corners[i] = center + size * float3(i & 1 ? .5f : -.5f, i & 2 ? .5f : -.5f, i & 4 ? .5f : -.5f);
                    for (int bit : {1, 2, 4})
                        if (i & bit)
                            line(corners[i ^ bit], corners[i]);
                }
            }
            else
            {
                auto center = WorldPoint(L, 2);
                float r = Size(L, 5, 1);
                for (int axis = 0; axis < 3; ++axis)
                {
                    auto a = center;
                    a[axis] += r;
                    for (int i = 1; i <= 32; ++i)
                    {
                        float angle = glm::two_pi<float>() * i / 32.f;
                        auto b = center;
                        b[axis] += r * std::cos(angle);
                        b[(axis + 1) % 3] += r * std::sin(angle);
                        line(a, b);
                        a = b;
                    }
                }
            }
            return 0;
        }

        int Bezier(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            ImGui::GetWindowDrawList()->AddBezierCubic(Point(L, ui, 2), Point(L, ui, 4), Point(L, ui, 6),
                                                       Point(L, ui, 8), Color(L, 10), Size(L, 11, 1) * ui.scale);
            return 0;
        }

        int Image(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto& tex = *static_cast<Handle*>(luaL_checkudata(L, 2, textureType));
            luaL_argcheck(L, tex.owner == &ui && tex.token == ui.epoch, 2, "expired texture");
            auto box = Bounds(L, ui, 3);
            ImVec2 uv0(0, 0), uv1(1, 1);
            if (!lua_isnoneornil(L, 7))
            {
                uv0 = {Number(L, 7), Number(L, 8)};
                uv1 = {Number(L, 9), Number(L, 10)};
            }
            ImGui::GetWindowDrawList()->AddImage(ui.context->iconAtlas, box.Min, box.Max, uv0, uv1);
            return 0;
        }

        int Clip(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto box = Bounds(L, ui, 2);
            luaL_checktype(L, 6, LUA_TFUNCTION);
            lua_pushvalue(L, 6);
            ImGui::PushClipRect(box.Min, box.Max, true);
            int status = lua_pcall(L, 0, 0, 0);
            ImGui::PopClipRect();
            return status == LUA_OK ? 0 : lua_error(L);
        }

        int HitTest(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto box = Bounds(L, ui, 2);
            lua_pushboolean(L, ImGui::IsItemHovered() && ImGui::IsMouseHoveringRect(box.Min, box.Max));
            return 1;
        }

        bool Focused()
        {
            return ImGui::IsWindowFocused() && (ImGui::IsItemActive() || ImGui::IsItemFocused()) &&
                !(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) && !ImGui::GetIO().WantTextInput &&
                !ImGui::GetIO().AppFocusLost;
        }

        int KeyPressed(lua_State* L)
        {
            Active(L, canvasType);
            const char* name = Label(L, 2);
            for (int key = ImGuiKey_Tab; key < ImGuiKey_GamepadStart; ++key)
                if (!std::strcmp(name, ImGui::GetKeyName(ImGuiKey(key))))
                {
                    lua_pushboolean(L, Focused() && ImGui::IsKeyPressed(ImGuiKey(key), lua_toboolean(L, 3)));
                    return 1;
                }
            return luaL_argerror(L, 2, "unknown keyboard key");
        }

        int Pointer(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto& io = ImGui::GetIO();
            bool hover = ImGui::IsItemHovered();
            bool active = ui.activeID == ImGui::GetItemID() && ImGui::IsItemActive();
            bool released =
                ui.activeID == ImGui::GetItemID() && !active && !ui.cancelled && ImGui::IsMouseReleased(ui.button);
            lua_createtable(L, 0, 20);
            auto flag = [&](const char* key, bool value)
            {
                lua_pushboolean(L, value);
                lua_setfield(L, -2, key);
            };
            auto number = [&](const char* key, float value)
            {
                lua_pushnumber(L, value);
                lua_setfield(L, -2, key);
            };
            bool valid = ImGui::IsMousePosValid();
            number("x", valid ? (io.MousePos.x - ui.x) / ui.scale : 0);
            number("y", valid ? (io.MousePos.y - ui.y) / ui.scale : 0);
            number("dx", io.MouseDelta.x / ui.scale);
            number("dy", io.MouseDelta.y / ui.scale);
            number("dt", io.DeltaTime);
            number("wheel", hover ? io.MouseWheel : 0);
            number("wheel_x", hover ? io.MouseWheelH : 0);
            flag("hovered", hover);
            flag("focused", Focused());
            flag("pressed", active && ImGui::IsItemActivated());
            flag("down", active);
            flag("dragging", active && ImGui::IsMouseDragging(ui.button));
            flag("released", released);
            flag("cancelled", ui.cancelled);
            flag("shift", io.KeyShift);
            flag("ctrl", io.KeyCtrl);
            flag("alt", io.KeyAlt);
            flag("super", io.KeySuper);
            if (active || released)
            {
                lua_pushstring(L, ui.button == 0 ? "left" : ui.button == 1 ? "right" : "middle");
                lua_setfield(L, -2, "button");
            }
            return 1;
        }

        int AssetDrop(lua_State* L)
        {
            auto& ui = Active(L, canvasType);
            auto& ctx = *ui.context;
            auto* payload = ImGui::GetDragDropPayload();
            if (!payload || !payload->IsDataType(assetPayload) || payload->DataSize != sizeof(DraggedAsset) ||
                ctx.readOnly || !ctx.library || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled))
                return 0;
            DraggedAsset drag;
            std::memcpy(&drag, payload->Data, sizeof(drag));
            if (drag.document != ctx.generation || drag.source[36] || drag.part[36])
                return 0;
            const char* filter = lua_isnoneornil(L, 2) ? nullptr : Label(L, 2);
            const char* kind;
            {
                auto asset = ctx.library->Find(drag.source);
                if (!asset)
                    return 0;
                auto* part = asset->catalog ? asset->catalog->Find(drag.part) : nullptr;
                if (drag.part[0] && !part)
                    return 0;
                static constexpr const char* kinds[] = {"Model", "Texture", "Environment", "Script"};
                kind = part ? partNames[int(part->type)] : kinds[int(asset->type)];
            }
            if ((filter && std::strcmp(filter, kind)) || !ImGui::BeginDragDropTarget())
                return 0;
            auto* accepted = ImGui::AcceptDragDropPayload(assetPayload, ImGuiDragDropFlags_AcceptBeforeDelivery);
            bool delivered = accepted && accepted->IsDelivery();
            ImGui::EndDragDropTarget();
            if (!accepted)
                return 0;
            lua_createtable(L, 0, 4);
            lua_pushstring(L, kind);
            lua_setfield(L, -2, "kind");
            lua_pushstring(L, drag.source);
            lua_setfield(L, -2, "source");
            if (*drag.part)
            {
                lua_pushstring(L, drag.part);
                lua_setfield(L, -2, "part");
            }
            lua_pushboolean(L, delivered);
            lua_setfield(L, -2, "delivered");
            return 1;
        }

        int Canvas(lua_State* L)
        {
            auto& ui = Active(L, panelType);
            const char* id = Label(L, 2);
            int callback = lua_isfunction(L, 3) ? 3 : 4;
            luaL_checktype(L, callback, LUA_TFUNCTION);
            float w = 0, h = 0;
            if (callback == 4)
            {
                luaL_checktype(L, 3, LUA_TTABLE);
                lua_getfield(L, 3, "width");
                w = Size(L, -1, 0);
                lua_getfield(L, 3, "height");
                h = Size(L, -1, 0);
            }
            lua_pushvalue(L, callback);
            HandleFor(L, canvasType, ui, ++ui.serial);
            Place(ui);
            auto avail = ImGui::GetContentRegionAvail();
            ImVec2 size(w ? w * ui.scale : std::max(1.f, avail.x), h ? h * ui.scale : std::max(1.f, avail.y));
            ImGui::InvisibleButton(id, size,
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle |
                                       ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_EnableNav);
            auto item = ImGui::GetItemID();
            auto min = ImGui::GetItemRectMin();
            ui.x = min.x;
            ui.y = min.y;
            ui.width = size.x / ui.scale;
            ui.height = size.y / ui.scale;
            ui.cancelled = false;
            // ImGui owns capture until release even if the pointer leaves the window.
            if (ImGui::IsItemActive() && GImGui->ActiveIdMouseButton >= 0)
            {
                ui.activeID = item;
                ui.button = GImGui->ActiveIdMouseButton;
            }
            if (ui.activeID == item &&
                (!Focused() || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                 (!ImGui::IsItemActive() && !ImGui::IsMouseReleased(ui.button))))
            {
                ui.Cancel();
                ui.cancelled = true;
            }
            if (Focused())
                ui.focusedID = item;
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            ui.canvas = ui.serial;
            ImGui::PushClipRect(min, ImGui::GetItemRectMax(), true);
            int status = lua_pcall(L, 1, 0, 0);
            ImGui::PopClipRect();
            ui.canvas = 0;
            if (ui.activeID == item && !ImGui::IsItemActive())
                ui.activeID = 0;
            if (status != LUA_OK)
            {
                ui.Cancel();
                return lua_error(L);
            }
            return 0;
        }
    } // namespace

    uint64_t ObjectPicker::Draw(const ScriptContext& ctx, const char* label, uint64_t current, const char* none,
                                float width, const std::unordered_set<uint64_t>* choices)
    {
        auto& scene = ctx.scene;
        uint64_t value = current;
        auto allowed = [&](uint64_t id) { return id && (!choices || choices->contains(id)); };
        auto live = [&](uint64_t id)
        {
            if (id)
                for (int i : scene.order)
                    if (scene.nodes[i].documentID == id)
                        return i;
            return -1;
        };
        auto selectedID = size_t(ctx.selected) < scene.nodes.size() ? scene.nodes[ctx.selected].documentID : 0;
        auto widget = ImGui::GetID(label);
        auto renew = [&]
        {
            frame = ImGui::GetFrameCount();
            restricted = choices != nullptr;
            if (choices)
                candidates = *choices;
        };
        bool disabled = ctx.readOnly || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
        if (ticket && field == widget)
        {
            if (disabled || document != ctx.generation || owner != selectedID || original != current)
                Cancel();
            else if (result)
            {
                if (allowed(result) && live(result) >= 0)
                    value = result;
                Cancel();
            }
            else
                renew();
        }
        bool active = Active() && field == widget;
        auto display = [&](int i)
        {
            auto& n = scene.nodes[i];
            return Format("{}  #{}", n.name.empty() ? "Unnamed" : n.name.c_str(), n.documentID);
        };
        int index = live(value);
        String preview = index >= 0 ? display(index)
            : value                 ? Format("Missing #{}", value)
                                    : String(none ? none : "Select object");
        ImGui::PushID(label);
        ImGui::BeginGroup();
        ImGui::BeginDisabled(ctx.readOnly);
        auto button = ImGui::GetFrameHeight();
        float total = width ? width * UI::Pixels(1) : ImGui::CalcItemWidth();
        ImGui::SetNextItemWidth(std::max(2 * button, total - (button + ImGui::GetStyle().ItemInnerSpacing.x)));
        ImGui::SetNextWindowSizeConstraints({std::max(UI::Pixels(235), total), 0}, {FLT_MAX, FLT_MAX});
        if (ImGui::BeginCombo("##object", active ? "Pick in viewport..." : preview.c_str()))
        {
            if (ImGui::IsWindowAppearing())
            {
                search[0] = 0;
                ImGui::SetKeyboardFocusHere();
                Cancel();
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            bool enter = ImGui::InputTextWithHint("##search", "Search by name", search, sizeof(search),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
            bool resetScroll = ImGui::IsItemEdited() || ImGui::IsWindowAppearing();
            std::vector<int> rows;
            for (int i : scene.order)
            {
                auto& node = scene.nodes[i];
                if (allowed(node.documentID) &&
                    (!search[0] ||
                     ImStristr(node.name.empty() ? "Unnamed" : node.name.c_str(), nullptr, search, nullptr)))
                    rows.push_back(i);
            }
            bool close = false;
            if (enter && !rows.empty())
            {
                value = scene.nodes[rows.front()].documentID;
                close = true;
            }
            ImGui::Separator();
            if (none && !search[0] && ImGui::Selectable(none, !value))
                value = 0;
            auto height = std::clamp(int(rows.size()), 1, 10) * ImGui::GetTextLineHeightWithSpacing();
            if (ImGui::BeginChild("##matches", {0, height}))
            {
                if (resetScroll)
                    ImGui::SetScrollY(0.f);
                if (rows.empty())
                    ImGui::TextDisabled("No matching objects");
                ImGuiListClipper clipper;
                clipper.Begin(int(rows.size()));
                while (clipper.Step())
                    for (int j = clipper.DisplayStart; j < clipper.DisplayEnd; ++j)
                    {
                        int i = rows[j];
                        auto& n = scene.nodes[i];
                        ImGui::PushID(i);
                        auto start = ImGui::GetCursorScreenPos();
                        if (ImGui::Selectable("##result", n.documentID == value, ImGuiSelectableFlags_NoAutoClosePopups,
                                              {0, ImGui::GetTextLineHeight()}))
                        {
                            value = n.documentID;
                            close = true;
                        }
                        auto line = display(i);
                        ImGui::GetWindowDrawList()->AddText(start, ImGui::GetColorU32(ImGuiCol_Text), line.c_str());
                        if (ImGui::IsItemHovered())
                        {
                            if (n.parent >= 0)
                                ImGui::SetTooltip("%s / %s", scene.nodes[n.parent].name.c_str(), line.c_str());
                            else if (ImGui::CalcTextSize(line.c_str()).x > ImGui::GetItemRectSize().x)
                                ImGui::SetTooltip("%s", line.c_str());
                        }
                        ImGui::PopID();
                    }
            }
            ImGui::EndChild();
            if (close)
                ImGui::CloseCurrentPopup();
            ImGui::EndCombo();
        }
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        if (Eyedropper(active, button))
        {
            Cancel();
            if (!active)
            {
                ticket = ++serial;
                document = ctx.generation;
                owner = selectedID;
                original = current;
                field = widget;
                renew();
            }
        }
        if (auto end = ImGui::FindRenderedTextEnd(label); end != label)
        {
            ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::TextUnformatted(label, end);
        }
        ImGui::EndDisabled();
        ImGui::EndGroup();
        ImGui::PopID();
        return value;
    }

    void ImmediateUI::InstallGameGizmos(lua_State* L)
    {
        // Play has its own Lua state. Expose only drawing methods, never panel input or editor handles.
        static const luaL_Reg methods[] = {
            {"size", CanvasSize}, {"measure", Measure}, {"text", DrawText<false>}, {"text_centered", DrawText<true>},
            {"line", Line}, {"rect", Rect<false>}, {"rect_filled", Rect<true>}, {"circle", OutlineCircle},
            {"circle_filled", Circle}, {"world_to_screen", WorldToScreen}, {"line3d", Wire<Shape::Line>},
            {"polyline3d", Wire<Shape::Polyline>}, {"box3d", Wire<Shape::Box>}, {"sphere3d", Wire<Shape::Sphere>}, {}};
        luaL_newmetatable(L, canvasType);
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        lua_newtable(L);
        luaL_setfuncs(L, methods, 0);
        lua_setfield(L, -2, "__index");
        lua_pop(L, 1);
    }

    void ImmediateUI::PushGameGizmos(lua_State* L)
    {
        scale = UI::Pixels(1);
        canvas = ++serial;
        HandleFor(L, canvasType, *this, canvas);
    }

    void ImmediateUI::Install(lua_State* L)
    {
        static const luaL_Reg controls[] = {{"available", Available},
                                            {"menu_bar", MenuBar},
                                            {"header", Header},
                                            {"text", Text},
                                            {"button", Button},
                                            {"checkbox", Checkbox},
                                            {"input_text", InputText},
                                            {"selectable", Selectable},
                                            {"combo", Combo},
                                            {"object_picker", ObjectField},
                                            {"drag_number", Numeric<false>},
                                            {"slider_number", Numeric<true>},
                                            {"row", Row},
                                            {"same_line", SameLine},
                                            {"separator", Separator},
                                            {"with_id", Scope<false>},
                                            {"disabled", Scope<true>},
                                            {"texture", Texture},
                                            {"canvas", Canvas},
                                            {}};
        static const luaL_Reg drawing[] = {{"size", CanvasSize},
                                           {"measure", Measure},
                                           {"text", DrawText<false>},
                                           {"line", Line},
                                           {"rect", Rect<false>},
                                           {"rect_filled", Rect<true>},
                                           {"circle_filled", Circle},
                                           {"triangle_filled", Triangle},
                                           {"bezier", Bezier},
                                           {"image", Image},
                                           {"clip", Clip},
                                           {"pointer", Pointer},
                                           {"key_pressed", KeyPressed},
                                           {"hit_test", HitTest},
                                           {"asset_drop", AssetDrop},
                                           {}};
        auto install = [&](const char* type, const luaL_Reg* methods)
        {
            luaL_newmetatable(L, type);
            lua_pushboolean(L, false);
            lua_setfield(L, -2, "__metatable");
            if (methods)
            {
                lua_newtable(L);
                luaL_setfuncs(L, methods, 0);
                lua_setfield(L, -2, "__index");
            }
            lua_pop(L, 1);
        };
        install(panelType, controls);
        install(canvasType, drawing);
        install(textureType, nullptr);
    }

    void ImmediateUI::Push(lua_State* L, const ScriptContext& ctx)
    {
        if (generation != ctx.generation)
            Cancel();
        generation = ctx.generation;
        context = &ctx;
        pickerTicket = 0;
        focusedID = 0;
        scale = UI::Pixels(1);
        epoch = ++serial;
        HandleFor(L, panelType, *this, epoch);
    }

    void ImmediateUI::Finish(bool success)
    {
        if (!success && context && context->objectPicker && pickerTicket &&
            context->objectPicker->ticket == pickerTicket)
            context->objectPicker->Cancel();
        context = nullptr;
        if (!success)
            Cancel();
    }

    bool ImmediateUI::HasKeyboardFocus() const
    {
        return focusedID && (GImGui->NavId == focusedID || ImGui::GetActiveID() == focusedID);
    }

    void ImmediateUI::Cancel()
    {
        focusedID = 0;
        if (activeID && ImGui::GetCurrentContext() && ImGui::GetActiveID() == activeID)
            ImGui::ClearActiveID();
        activeID = 0;
    }
} // namespace Editor
