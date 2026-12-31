include(FetchContent)
include("${FOUNDATION_ROOT_DIR}/ThirdParty/json.cmake")
FetchContent_Declare(imguizmo
    GIT_REPOSITORY https://github.com/hrydgard/ImGuizmo
    GIT_TAG 5088891e308f14556c6c961aac1be79e1fc1850f
)
FetchContent_MakeAvailable(imguizmo stb)
include("${FOUNDATION_ROOT_DIR}/ThirdParty/stb.cmake")
add_library(Foundation_SceneDocument STATIC Wave.cpp Armature.cpp IK.cpp Document.cpp DocumentJSON.cpp DocumentFile.cpp CookedGeometry.cpp ModelCatalog.cpp ClipBinding.cpp ProjectLibrary.cpp ProductCache.cpp Scene.cpp HierarchySelection.cpp Import.cpp ViewLUTs.cpp)
# Keep JSON parser exceptions local to the codecs and job reader.
set_source_files_properties(DocumentJSON.cpp ModelCatalog.cpp SceneJob.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
if(MSVC)
    set_property(SOURCE DocumentJSON.cpp ModelCatalog.cpp SceneJob.cpp APPEND PROPERTY COMPILE_OPTIONS /EHsc /U_HAS_EXCEPTIONS)
else()
    set_property(SOURCE DocumentJSON.cpp ModelCatalog.cpp SceneJob.cpp APPEND PROPERTY COMPILE_OPTIONS -fexceptions)
endif()
target_link_libraries(Foundation_SceneDocument PRIVATE Foundation_Lua cgltf nlohmann_json::nlohmann_json PUBLIC Foundation_AssetImporter Foundation_GPUScene SDL3::SDL3)
add_executable(SceneCooker SceneCooker.cpp)
target_link_libraries(SceneCooker PRIVATE Foundation_SceneDocument)
add_executable(Editor WIN32
    SceneJob.cpp OfflineBake.cpp
    Main.cpp Animator.cpp Behaviour.cpp Gameplay.cpp PlayAudio.cpp DocumentEditor.cpp PlaySession.cpp EditorPlay.cpp ScriptPackage.cpp ImmediateUI.cpp TimelineView.cpp TimelineEvaluator.cpp ScriptScene.cpp ScriptUI.cpp AssetLoad.cpp AssetsPanel.cpp View.cpp Workspace.cpp Hierarchy.cpp Timeline.cpp Inspector.cpp Analysis.cpp
    Style.cpp Fonts/SystemFonts.cpp Shading.cpp Console.cpp Diagnostics.cpp HardwareStats.cpp Profiler.cpp SceneIcons.cpp LightGizmos.cpp ProbeGizmos.cpp Navigation.cpp RenderImage.cpp Probes.cpp
    MaterialPresets.cpp Primitives.cpp Progress.cpp ProbePreview.cpp Lightmapper.cpp LightmapInspector.cpp
    "${imguizmo_SOURCE_DIR}/ImGuizmo.cpp"
)
FetchContent_GetProperties(bc7enc SOURCE_DIR bc7enc_dir)
target_sources(Editor PRIVATE "${bc7enc_dir}/bc7decomp.cpp")
if(WIN32)
    target_sources(Editor PRIVATE Fonts/Windows.cpp)
    target_link_libraries(Editor PRIVATE dwrite dxgi)
elseif(APPLE)
    target_sources(Editor PRIVATE Fonts/MacOS.cpp)
    target_link_libraries(Editor PRIVATE "-framework CoreFoundation" "-framework CoreText")
else()
    find_package(Fontconfig QUIET)
    target_sources(Editor PRIVATE Fonts/Linux.cpp)
    if(Fontconfig_FOUND)
        target_link_libraries(Editor PRIVATE Fontconfig::Fontconfig)
        target_compile_definitions(Editor PRIVATE EDITOR_HAS_FONTCONFIG=1)
    else()
        message(STATUS "Fontconfig unavailable, Editor will use bundled fonts only")
    endif()
endif()
target_include_directories(Editor PRIVATE "${imguizmo_SOURCE_DIR}" "${bc7enc_dir}")
target_link_libraries(Editor PRIVATE nlohmann_json::nlohmann_json ThirdParty_ImGui ThirdParty_STB Foundation_LightmapExport Foundation_Scripting Foundation_PhysicsNative Foundation_SceneDocument Foundation_Rasterizer Foundation_RealtimePathtracer
    Foundation_ProgressivePathtracer Foundation_RenderUtils)
if(TARGET Foundation_VolumeDensityBake)
    target_link_libraries(Editor PRIVATE Foundation_VolumeDensityBake)
    target_compile_definitions(Editor PRIVATE FOUNDATION_EDITOR_VOLUME_IMPORT=1)
endif()
FetchContent_GetProperties(imgui SOURCE_DIR editor_imgui_source_dir)
configure_file("${editor_imgui_source_dir}/misc/fonts/Roboto-Medium.ttf" "${DERIVED_DATA_DIR}/Fonts/Roboto-Medium.ttf" COPYONLY)
add_custom_target(EditorData
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/Data" "${DERIVED_DATA_DIR}/Editor"
    COMMENT "Copying Editor assets"
    VERBATIM)
add_dependencies(Editor EditorData)
target_sources(Editor PRIVATE PlayPhysics.cpp PlayCape.cpp)
include(slangc_compile)
foreach(shader IN ITEMS EditorPickObject EditorLightGizmo EditorProbeOccupancy EditorProbeGizmo EditorProbeMetrics EditorProbePreview EditorLightBVH EditorFocusGuide EditorCaptureStill)
    slangc_compile(Shader_${shader} SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/${shader}.slang" OUTPUT_DIR "${SHADER_BUILD_DIR}"
        INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders")
    add_dependencies(Editor Shader_${shader})
endforeach()
slangc_compile(Shader_EditorCapturePreview SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/EditorProbePreview.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "EditorCapturePreview"
    INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders" DEFINES EDITOR_CAPTURE_PREVIEW=1)
add_dependencies(Editor Shader_EditorCapturePreview)
include(Display.cmake)
add_dependencies(Editor Shader_EditorDisplay Shader_EditorMatcap Foundation_Shaders)

if(FOUNDATION_WITH_TESTS)
    add_executable(EditorHardwareStatsTests Tests/HardwareStats.cpp)
    target_link_libraries(EditorHardwareStatsTests PRIVATE Foundation_Core)
    add_test(NAME EditorHardwareStats COMMAND EditorHardwareStatsTests)
    add_executable(EditorLightmapTests Tests/Lightmap.cpp)
    target_link_libraries(EditorLightmapTests PRIVATE Foundation_LightmapExport ThirdParty_STB)
    add_test(NAME EditorLightmapExport COMMAND EditorLightmapTests "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME EditorBatchCook COMMAND ${CMAKE_COMMAND} "-DEDITOR=$<TARGET_FILE:Editor>"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/Tests/BatchCook.cmake")
    add_executable(EditorProjectTests Tests/ProjectLibrary.cpp "${bc7enc_dir}/bc7decomp.cpp")
    target_include_directories(EditorProjectTests PRIVATE "${bc7enc_dir}")
    target_link_libraries(EditorProjectTests PRIVATE Foundation_SceneDocument)
    add_dependencies(EditorProjectTests SceneCooker)
    add_test(NAME EditorProjectLibrary COMMAND EditorProjectTests "${CMAKE_CURRENT_BINARY_DIR}" "$<TARGET_FILE:SceneCooker>")
    add_executable(EditorDocumentTests Tests/Document.cpp)
    target_link_libraries(EditorDocumentTests PRIVATE Foundation_SceneDocument)
    add_test(NAME EditorDocumentHistory COMMAND EditorDocumentTests "${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(EditorScriptTests Tests/ScriptPackage.cpp Animator.cpp Behaviour.cpp Gameplay.cpp PlayAudio.cpp PlaySession.cpp ScriptPackage.cpp ImmediateUI.cpp TimelineView.cpp TimelineEvaluator.cpp ScriptScene.cpp)
    add_dependencies(EditorScriptTests EditorData)
    target_sources(EditorScriptTests PRIVATE PlayPhysics.cpp PlayCape.cpp Progress.cpp Tests/Timeline.cpp Tests/ImmediateUI.cpp Tests/FoxStage.cpp Tests/Lightwell.cpp Tests/Sunspire.cpp Tests/Orbit.cpp Tests/PlayDevices.cpp)
    target_link_libraries(EditorScriptTests PRIVATE ThirdParty_ImGui Foundation_Scripting Foundation_PhysicsNative Foundation_SceneDocument)
    add_test(NAME EditorImmediateUI COMMAND EditorScriptTests --ui
        "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Scripts/immediate.lua"
        "${DERIVED_DATA_DIR}/Editor/Packages/Canvas/editor.lua")
    add_test(NAME EditorTimeline COMMAND EditorScriptTests --timeline "${DERIVED_DATA_DIR}/Editor/Packages")
    add_test(NAME EditorFoxStage COMMAND EditorScriptTests --fox-stage
        "${CMAKE_CURRENT_SOURCE_DIR}/Manual/Examples/FoxStage" "${DERIVED_DATA_DIR}/Editor/Packages"
        "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME EditorOrbit COMMAND EditorScriptTests --orbit
        "${CMAKE_CURRENT_SOURCE_DIR}/Manual/Examples/Orbit" "${DERIVED_DATA_DIR}/Editor/Packages"
        "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME EditorSunspire COMMAND EditorScriptTests --sunspire
        "${CMAKE_CURRENT_SOURCE_DIR}/Manual/Examples/Sunspire" "${CMAKE_CURRENT_BINARY_DIR}")
    add_test(NAME EditorLightwell COMMAND EditorScriptTests --lightwell
        "${CMAKE_CURRENT_SOURCE_DIR}/Manual/Examples/Lightwell" "${CMAKE_CURRENT_BINARY_DIR}")
    set(marble_example "${CMAKE_CURRENT_SOURCE_DIR}/Manual/Examples/Marble")
    add_test(NAME EditorProjectBehaviours COMMAND EditorScriptTests --project-behaviours
        "${marble_example}" "${DERIVED_DATA_DIR}/Editor/Packages" "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(EditorProjectBehaviours PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
    add_test(NAME EditorPlayDevices COMMAND EditorScriptTests --devices
        "${CMAKE_CURRENT_BINARY_DIR}" "${marble_example}/Assets/Audio/Impact.wav")
    set_tests_properties(EditorPlayDevices PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_AUDIO_DRIVER=disk")
    add_test(NAME EditorLuaPackages COMMAND EditorScriptTests "${CMAKE_CURRENT_BINARY_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Scripts/transactions.lua"
        "${DERIVED_DATA_DIR}/Editor/Packages/TriLight/editor.lua")
endif()
