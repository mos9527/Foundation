include(FetchContent)
FetchContent_Declare(imguizmo
    GIT_REPOSITORY https://github.com/hrydgard/ImGuizmo
    GIT_TAG 5088891e308f14556c6c961aac1be79e1fc1850f
)
FetchContent_MakeAvailable(imguizmo stb)
include("${FOUNDATION_ROOT_DIR}/ThirdParty/stb.cmake")
add_library(Foundation_SceneDocument STATIC Document.cpp DocumentFile.cpp CookedGeometry.cpp ProjectLibrary.cpp Scene.cpp Import.cpp ViewLUTs.cpp)
target_link_libraries(Foundation_SceneDocument PUBLIC Foundation_AssetImporter Foundation_GPUScene SDL3::SDL3)
add_executable(SceneCooker SceneCooker.cpp)
target_link_libraries(SceneCooker PRIVATE Foundation_SceneDocument)
add_executable(Editor WIN32
    Main.cpp DocumentEditor.cpp PlaySession.cpp EditorPlay.cpp ScriptPackage.cpp ScriptScene.cpp ScriptUI.cpp AssetLoad.cpp AssetsPanel.cpp View.cpp Workspace.cpp Hierarchy.cpp Timeline.cpp Inspector.cpp Analysis.cpp
    Style.cpp Shading.cpp Console.cpp Diagnostics.cpp SceneIcons.cpp LightGizmos.cpp Navigation.cpp RenderImage.cpp
    MaterialPresets.cpp Primitives.cpp
    "${imguizmo_SOURCE_DIR}/ImGuizmo.cpp"
)
target_include_directories(Editor PRIVATE "${imguizmo_SOURCE_DIR}")
target_link_libraries(Editor PRIVATE ThirdParty_ImGui ThirdParty_STB Foundation_Scripting Foundation_Physics Foundation_SceneDocument Foundation_Rasterizer Foundation_RealtimePathtracer
    Foundation_ProgressivePathtracer Foundation_RenderUtils)
if(TARGET Foundation_VolumeDensityBake)
    target_link_libraries(Editor PRIVATE Foundation_VolumeDensityBake)
    target_compile_definitions(Editor PRIVATE FOUNDATION_EDITOR_VOLUME_IMPORT=1)
endif()
FetchContent_GetProperties(imgui SOURCE_DIR editor_imgui_source_dir)
target_sources(Editor PRIVATE "${editor_imgui_source_dir}/misc/cpp/imgui_stdlib.cpp")
configure_file("${editor_imgui_source_dir}/misc/fonts/Roboto-Medium.ttf" "${DERIVED_DATA_DIR}/Fonts/Roboto-Medium.ttf" COPYONLY)
add_custom_target(EditorData
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Data" "${DERIVED_DATA_DIR}/Editor"
    COMMENT "Copying Editor assets"
    VERBATIM)
add_dependencies(Editor EditorData)
target_sources(Editor PRIVATE PlayPhysics.cpp)
include(slangc_compile)
foreach(shader IN ITEMS EditorDisplay EditorPickObject EditorLightGizmo EditorLightBVH EditorFocusGuide EditorCaptureStill)
    slangc_compile(Shader_${shader} SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/${shader}.slang" OUTPUT_DIR "${SHADER_BUILD_DIR}"
        INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders")
    add_dependencies(Editor Shader_${shader})
endforeach()
slangc_compile(Shader_EditorMatcap SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/EditorDisplay.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "EditorMatcap"
    INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders" DEFINES EDITOR_MATCAP=1)
add_dependencies(Editor Shader_EditorMatcap Foundation_Shaders)

if(FOUNDATION_WITH_TESTS)
    add_executable(EditorProjectTests Tests/ProjectLibrary.cpp)
    target_link_libraries(EditorProjectTests PRIVATE Foundation_SceneDocument)
    add_test(NAME EditorProjectLibrary COMMAND EditorProjectTests "${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(EditorDocumentTests Tests/Document.cpp)
    target_link_libraries(EditorDocumentTests PRIVATE Foundation_SceneDocument)
    add_test(NAME EditorDocumentHistory COMMAND EditorDocumentTests "${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(EditorScriptTests Tests/ScriptPackage.cpp PlaySession.cpp ScriptPackage.cpp ScriptScene.cpp)
    add_dependencies(EditorScriptTests EditorData)
    target_sources(EditorScriptTests PRIVATE PlayPhysics.cpp Primitives.cpp)
    target_link_libraries(EditorScriptTests PRIVATE Foundation_Scripting Foundation_Physics Foundation_SceneDocument)
    add_test(NAME EditorLuaPackages COMMAND EditorScriptTests "${CMAKE_CURRENT_BINARY_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Scripts/transactions.lua"
        "${DERIVED_DATA_DIR}/Editor/Packages/TriLight/editor.lua")
endif()
