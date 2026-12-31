cmake_minimum_required(VERSION 3.26)

include(slangc_compile)
slangc_compile(Shader_DynamicFoliage
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/DynamicFoliage.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}"
    INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders"
)

add_library(Example_Renderer STATIC Examples.cpp)
target_link_libraries(Example_Renderer PUBLIC Example_Common Foundation_AssetImporter Foundation_GPUScene Foundation_Rasterizer Foundation_ProgressivePathtracer Foundation_RealtimePathtracer)
target_include_directories(Example_Renderer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_example(ExampleRenderer_Gltf "Gltf.cpp")
target_sources(ExampleRenderer_Gltf PRIVATE GltfViewer.cpp GltfPanel.cpp)
include("${FOUNDATION_ROOT_DIR}/Editor/Display.cmake")
# The example also builds without the Editor target, including on Android.
set(viewer_data "${FOUNDATION_ROOT_DIR}/Editor/Data")
file(GLOB viewer_presets RELATIVE "${viewer_data}" CONFIGURE_DEPENDS
    "${viewer_data}/Matcaps/*.png" "${viewer_data}/ViewLUTs/view_lut_sdr_*.dds")
foreach(preset IN LISTS viewer_presets)
    configure_file("${viewer_data}/${preset}" "${DERIVED_DATA_DIR}/Editor/${preset}" COPYONLY)
endforeach()
if(NOT ANDROID)
    target_sources(ExampleRenderer_Gltf PRIVATE Lightmap.cpp LightmapExport.cpp)
    target_link_libraries(ExampleRenderer_Gltf PRIVATE Foundation_LightmapExport)
endif()
target_link_libraries(ExampleRenderer_Gltf PRIVATE Example_Renderer ThirdParty_ImGui)
add_dependencies(ExampleRenderer_Gltf Foundation_Shaders Shader_EditorDisplay Shader_EditorMatcap)
if(ANDROID)
    configure_file("${FOUNDATION_ROOT_DIR}/Editor/Manual/Examples/Marble/Assets/Course.glb"
                   "${ASSET_BUILD_DIR}/Course.glb" COPYONLY)
endif()

slangc_compile(Shader_ProbeBricks
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ProbeBricks.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}"
    INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders"
)
add_example(ExampleRenderer_Probes "Probes.cpp")
target_sources(ExampleRenderer_Probes PRIVATE Probes/Rooms.cpp Probes/Rotunda.cpp Probes/Preview.cpp
    Probes/Bricks.cpp Probes/Checks.cpp)
target_link_libraries(ExampleRenderer_Probes PRIVATE Example_Renderer ThirdParty_ImGui)
add_dependencies(ExampleRenderer_Probes Foundation_Shaders Shader_PostprocessBasic Shader_ProbeBricks)

slangc_compile(Shader_ProbeStressCompare
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ProbeStressCompare.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}"
)
slangc_compile(Shader_ProbeStressCompareFaces
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ProbeStressCompare.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME ProbeStressCompareFaces
    DEFINES PROBE_FACES=1
)
add_example(ExampleRenderer_ProbeStressTest "ProbeStressTest.cpp")
target_link_libraries(ExampleRenderer_ProbeStressTest PRIVATE Example_Renderer)
add_dependencies(ExampleRenderer_ProbeStressTest Foundation_Shaders Shader_PostprocessBasic Shader_ProbeStressCompare
                 Shader_ProbeStressCompareFaces)

add_example(ExampleRenderer_Dynamic "Dynamic.cpp")
target_link_libraries(ExampleRenderer_Dynamic PUBLIC Example_Common Example_Renderer)
add_dependencies(ExampleRenderer_Dynamic Foundation_Shaders Shader_PostprocessBasic Shader_DynamicFoliage)

add_example(ExampleRenderer_Materials "Materials.cpp")
target_sources(ExampleRenderer_Materials PRIVATE Materials/Scene.cpp Materials/Checks.cpp)
target_link_libraries(ExampleRenderer_Materials PRIVATE Example_Renderer)
add_dependencies(ExampleRenderer_Materials Foundation_Shaders Shader_PostprocessBasic)

if(NOT ANDROID)
    add_example(ExampleRenderer_VisbilityBufferDebug "VisibilityBufferDebug.cpp")
    target_link_libraries(ExampleRenderer_VisbilityBufferDebug PRIVATE Example_Renderer)
    add_dependencies(ExampleRenderer_VisbilityBufferDebug Foundation_Shaders)
endif()

if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    # Keep instrumented shaders out of the renderer's normal Data/Shaders tree.
    set(probe_dir "${CMAKE_CURRENT_BINARY_DIR}/VisibilityBufferDebug")
    add_custom_target(ExampleRenderer_VisbilityBufferDebug_Package
        COMMAND "${CMAKE_COMMAND}"
            "-Dexe=$<TARGET_FILE:ExampleRenderer_VisbilityBufferDebug>"
            "-Dshaders=${SHADER_BUILD_DIR}" "-Dprobe=${probe_dir}"
            "-Darchive=${CMAKE_BINARY_DIR}/ExampleRenderer_VisbilityBufferDebug.zip"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/PackageVisibilityBufferDebug.cmake"
        DEPENDS ExampleRenderer_VisbilityBufferDebug VERBATIM)
    function(visibility_probe_shader source name stage)
        slangc_compile(Shader_VBD_${name}
            SOURCE "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders/${source}.slang"
            OUTPUT_DIR "${probe_dir}" OUTPUT_NAME "${name}"
            CAPABILITIES SPV_GOOGLE_user_type spvGroupNonUniformBallot spvGroupNonUniformArithmetic
            DEFINES VBD_STAGE=${stage} ${ARGN})
        set_property(TARGET Shader_VBD_${name} PROPERTY EXCLUDE_FROM_ALL TRUE)
        add_dependencies(ExampleRenderer_VisbilityBufferDebug_Package Shader_VBD_${name})
    endfunction()
    visibility_probe_shader(EMSBasic EMSBasic 1)
    visibility_probe_shader(EMSBasic EMSBasic_Masked 1 RASTER_MASKED=1)
    visibility_probe_shader(ECSVisibilityDebug ECSVisibilityDebug 2)
    visibility_probe_shader(ECSMaterialResolve ECSMaterialResolve 3)
    visibility_probe_shader(ECSMaterialResolve ECSMaterialResolve_Unlit 3 MATERIAL_UNLIT=1)
    visibility_probe_shader(ECSMaterialClassify ECSMaterialClassify 4)
endif()

add_example(ExampleRenderer_OIT "OIT.cpp")
target_link_libraries(ExampleRenderer_OIT PRIVATE Example_Renderer)
add_dependencies(ExampleRenderer_OIT Foundation_Shaders Shader_PostprocessBasic)

if(TARGET Foundation_VolumeDensityBake)
    add_example(ExampleRenderer_Volume "Volume.cpp")
    target_sources(ExampleRenderer_Volume PRIVATE VolumeCornell.cpp)
    target_link_libraries(ExampleRenderer_Volume PRIVATE Example_Renderer Foundation_VolumeDensityBake)
    add_dependencies(ExampleRenderer_Volume Foundation_Shaders Shader_PostprocessBasic)
    if(NOT CMAKE_CROSSCOMPILING)
        add_executable(VolumeBake VolumeBake.cpp)
        target_link_libraries(VolumeBake PRIVATE Foundation_VolumeDensityBake)
    endif()
endif()

if (FOUNDATION_WITH_JOLT_EXAMPLES) 
    add_library(Example_Jolt STATIC Jolt/JoltGPUScene.cpp)
    target_link_libraries(Example_Jolt PUBLIC Example_Common Foundation_Physics Example_Renderer)

    add_example(ExampleRenderer_JoltPhysics "JoltPhysics.cpp")
    target_link_libraries(ExampleRenderer_JoltPhysics PUBLIC Example_Jolt)
    add_dependencies(ExampleRenderer_JoltPhysics Foundation_Shaders Shader_PostprocessBasic)
endif()

if (WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    # Apparently it *is* quite easy to integrate. Let's have some fun       
    add_example(ExampleRenderer_SM64 "SM64/SM64.cpp")
    target_link_libraries(ExampleRenderer_SM64 PUBLIC Example_Common Example_Renderer)
    add_dependencies(ExampleRenderer_SM64 Foundation_Shaders Shader_PostprocessBasic)
endif()
