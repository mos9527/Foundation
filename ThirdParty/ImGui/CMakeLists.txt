cmake_minimum_required(VERSION 3.26)

include(FetchContent)
FetchContent_MakeAvailable(imgui)

add_library(ThirdParty_ImGui STATIC)
# ImGui and its consumers must compile the headers with the same configuration.
target_compile_definitions(ThirdParty_ImGui PUBLIC
    IMGUI_DISABLE_OBSOLETE_FUNCTIONS
    IMGUI_DEFINE_MATH_OPERATORS
    IMGUI_DISABLE_DEFAULT_ALLOCATORS
)
target_sources(ThirdParty_ImGui PRIVATE
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    "Bindings/ImGui.cpp"
    "Fonts/PlexSansIcon.c"
)
target_include_directories(ThirdParty_ImGui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    .
)

if (UNIX AND NOT APPLE)    
    target_include_directories(ThirdParty_ImGui PUBLIC ${X11_INCLUDE_DIR})
    target_link_libraries(ThirdParty_ImGui PUBLIC ${X11_LIBRARIES})
endif()

target_link_libraries(ThirdParty_ImGui PUBLIC
    Foundation_RenderCore
    Foundation_RHIVulkan
)

# Shader
include(slangc_compile)
slangc_compile(
    "Shader_ImGui"
    SOURCE          "${CMAKE_CURRENT_LIST_DIR}/Bindings/ImGui.slang"
    OUTPUT_DIR      "${SHADER_BUILD_DIR}"
    INCLUDE_DIRS    "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders"
)
add_dependencies(
    ThirdParty_ImGui
    Shader_ImGui
)
