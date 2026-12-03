// Bundled matcap presets
#pragma once
#include <iterator>

struct MatcapEntry
{
    const char* label;
    const char* path;
};

inline constexpr MatcapEntry kMatcaps[] = {
    {"Clay Studio", "Data/Editor/Matcaps/clay_studio.png"},
    {"Basic 1", "Data/Editor/Matcaps/basic_1.png"},
    {"Basic 2", "Data/Editor/Matcaps/basic_2.png"},
    {"Basic Dark", "Data/Editor/Matcaps/basic_dark.png"},
    {"Basic Side", "Data/Editor/Matcaps/basic_side.png"},
    {"Ceramic Dark", "Data/Editor/Matcaps/ceramic_dark.png"},
    {"Ceramic Lightbulb", "Data/Editor/Matcaps/ceramic_lightbulb.png"},
    {"Check Normal +Y", "Data/Editor/Matcaps/check_normal+y.png"},
    {"Check Rim Dark", "Data/Editor/Matcaps/check_rim_dark.png"},
    {"Check Rim Light", "Data/Editor/Matcaps/check_rim_light.png"},
    {"Clay Brown", "Data/Editor/Matcaps/clay_brown.png"},
    {"Clay Muddy", "Data/Editor/Matcaps/clay_muddy.png"},
    {"Jade", "Data/Editor/Matcaps/jade.png"},
    {"Metal Anisotropic", "Data/Editor/Matcaps/metal_anisotropic.png"},
    {"Metal Carpaint", "Data/Editor/Matcaps/metal_carpaint.png"},
    {"Metal Lead", "Data/Editor/Matcaps/metal_lead.png"},
    {"Metal Shiny", "Data/Editor/Matcaps/metal_shiny.png"},
    {"Pearl", "Data/Editor/Matcaps/pearl.png"},
    {"Reflection Check Horizontal", "Data/Editor/Matcaps/reflection_check_horizontal.png"},
    {"Reflection Check Vertical", "Data/Editor/Matcaps/reflection_check_vertical.png"},
    {"Resin", "Data/Editor/Matcaps/resin.png"},
    {"Skin", "Data/Editor/Matcaps/skin.png"},
    {"Toon", "Data/Editor/Matcaps/toon.png"},
    {"Flat", "Data/Editor/Matcaps/flat.png"},
};

inline constexpr int kMatcapCount = std::size(kMatcaps);
inline constexpr int kDefaultMatcap = 11;
