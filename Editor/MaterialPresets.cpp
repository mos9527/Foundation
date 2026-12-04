#include "Workspace.hpp"
#include <glm/gtc/color_space.hpp>

namespace Editor
{
    namespace
    {
        struct HairColor
        {
            const char* name;
            float3 srgb;
        };
        constexpr HairColor hairColors[] = {
            {"Blond", {.94f, .87f, .52f}},       {"Dark blond", {.63f, .43f, .24f}},
            {"Medium brown", {.38f, .19f, .06f}}, {"Dark brown", {.12f, .06f, .03f}},
            {"Black", {.015f, .010f, .008f}},     {"Auburn", {.42f, .14f, .09f}},
            {"Red", {.67f, .25f, .025f}},         {"Gray", {.50f, .50f, .48f}},
            {"White", {.90f, .90f, .86f}}};

        struct PrincipledPreset
        {
            const char* name;
            float3 srgb;
            float metallic{}, roughness{.5f}, transmission{}, ior{1.5f}, anisotropy{};
            float3 sheen{};
            float sheenRoughness{}, clearcoat{}, coatRoughness{}, subsurface{}, scale{.05f};
            float3 subsurfaceSRGB{1}, radius{1, .2f, .1f};

            void Apply(GSMaterial& m) const
            {
                m.baseColorFactor = float4(glm::convertSRGBToLinear(srgb), m.baseColorFactor.w);
                m.metallicFactor = metallic;
                m.roughnessFactor = roughness;
                m.transmissionFactor = transmission;
                m.ior = ior;
                m.specularFactor = 1;
                m.specularColorFactor = float3(1);
                m.anisotropyStrength = anisotropy;
                m.anisotropyRotation = 0;
                m.sheenColorFactor = sheen;
                m.sheenRoughnessFactor = sheenRoughness;
                m.clearcoatFactor = clearcoat;
                m.clearcoatRoughnessFactor = coatRoughness;
                m.subsurfaceFactor = subsurface;
                m.subsurfaceScale = scale;
                m.subsurfaceColor = glm::convertSRGBToLinear(subsurfaceSRGB);
                m.subsurfaceRadius = radius;
            }
        };
        constexpr PrincipledPreset principledPresets[] = {
            {.name = "Matte", .srgb = {.60f, .60f, .60f}, .roughness = .9f},
            {.name = "Plastic", .srgb = {.12f, .32f, .80f}, .roughness = .28f, .ior = 1.46f},
            {.name = "Rubber", .srgb = {.025f, .025f, .025f}, .roughness = .82f, .ior = 1.52f},
            {.name = "Glass", .srgb = {.96f, .99f, 1}, .roughness = .02f, .transmission = 1},
            {.name = "Gold", .srgb = {1, .71f, .22f}, .metallic = 1, .roughness = .2f},
            {.name = "Copper", .srgb = {.95f, .45f, .22f}, .metallic = 1, .roughness = .24f},
            {.name = "Brushed steel", .srgb = {.72f, .74f, .76f}, .metallic = 1, .roughness = .34f, .anisotropy = .8f},
            {.name = "Car paint", .srgb = {.55f, .015f, .02f}, .roughness = .24f, .clearcoat = 1, .coatRoughness = .06f},
            {.name = "Ceramic", .srgb = {.92f, .90f, .84f}, .roughness = .18f, .ior = 1.54f,
             .clearcoat = .15f, .coatRoughness = .08f},
            {.name = "Satin", .srgb = {.16f, .06f, .24f}, .roughness = .42f, .anisotropy = .35f,
             .sheen = {.35f, .18f, .45f}, .sheenRoughness = .3f},
            {.name = "Wax", .srgb = {.90f, .58f, .28f}, .roughness = .48f, .subsurface = .7f, .scale = .12f,
             .subsurfaceSRGB = {1, .38f, .12f}, .radius = {1, .35f, .15f}},
            {.name = "Skin", .srgb = {.72f, .38f, .28f}, .roughness = .52f, .subsurface = 1, .scale = .08f,
             .radius = {1, .35f, .2f}}};

        bool SwatchButton(const char* name, float3 srgb)
        {
            ImGui::TableNextColumn();
            float3 hover = mix(srgb, float3(1), .12f);
            float ink = dot(glm::convertSRGBToLinear(srgb), float3(.2126f, .7152f, .0722f)) > .18f ? 0.f : 1.f;
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(ink, ink, ink, 1));
            ImVec4 color(srgb.x, srgb.y, srgb.z, 1);
            ImGui::PushStyleColor(ImGuiCol_Button, color);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(hover.x, hover.y, hover.z, 1));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, color);
            bool clicked = ImGui::Button(name, {-FLT_MIN, 0});
            ImGui::PopStyleColor(4);
            return clicked;
        }
    } // namespace

    void Workspace::DrawMaterialPresets()
    {
        auto& m = scene->materials[activeMaterial];
        ImGui::TextDisabled("%s", scene->materialNames[activeMaterial].c_str());
        float cellWidth = ImGui::CalcTextSize("Medium brown").x +
            2 * (ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().CellPadding.x);
        int columns = std::clamp(int(ImGui::GetContentRegionAvail().x / cellWidth), 1, 3);
        if (!ImGui::BeginTable("##swatches", columns, ImGuiTableFlags_SizingStretchSame))
            return;
        if (m.shaderBlockID == 1)
        {
            for (auto const& color : hairColors)
                if (SwatchButton(color.name, color.srgb))
                {
                    m.baseColorFactor = float4(glm::convertSRGBToLinear(color.srgb), m.baseColorFactor.w);
                    Edited("Apply Hair Color", Fields(Section::Materials));
                }
        }
        else
        {
            for (auto const& preset : principledPresets)
                if (SwatchButton(preset.name, preset.srgb))
                {
                    preset.Apply(m);
                    Edited("Apply Material Preset", Fields(Section::Materials));
                }
        }
        ImGui::EndTable();
    }
} // namespace Editor
