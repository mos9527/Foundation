cmake_minimum_required(VERSION 3.26)

include(slangc_compile)
slangc_compile(Shader_DynamicFoliage
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/DynamicFoliage.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}"
    INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders"
)

add_library(Example_Renderer STATIC Examples.cpp)
target_link_libraries(Example_Renderer PUBLIC Example_Common Foundation_GPUScene Foundation_Rasterizer Foundation_ProgressivePathtracer Foundation_RealtimePathtracer)
target_include_directories(Example_Renderer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_example(ExampleRenderer_Dynamic "Dynamic.cpp")
target_link_libraries(ExampleRenderer_Dynamic PUBLIC Example_Common Example_Renderer)
add_dependencies(ExampleRenderer_Dynamic Foundation_Shaders Shader_PostprocessBasic Shader_DynamicFoliage)

add_example(ExampleRenderer_Volume "Volume.cpp")
target_link_libraries(ExampleRenderer_Volume PRIVATE Example_Renderer)
add_dependencies(ExampleRenderer_Volume Foundation_Shaders Shader_PostprocessBasic)

# NanoVDB decoding is confined to the CPU importer shared by the demo and the offline baker.
FetchContent_Declare(nanovdb
    URL https://codeload.github.com/AcademySoftwareFoundation/openvdb/tar.gz/refs/tags/v12.1.1
    URL_HASH SHA256=ccd0ea1669a53c7c13087a08ac5a1351041c4cdd308f6d6f591074a106fcb565
    SOURCE_SUBDIR header_only)
FetchContent_MakeAvailable(nanovdb)
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    set(volume_zlib ZLIB::ZLIB)
else()
    FetchContent_Declare(volume_zlib
        URL https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v1.3.1
        URL_HASH SHA256=17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c
        EXCLUDE_FROM_ALL)
    set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(volume_zlib)
    set(volume_zlib zlibstatic)
endif()
add_library(Example_VolumeDensityBake STATIC VolumeDensityBake.cpp)
target_include_directories(Example_VolumeDensityBake SYSTEM PRIVATE "${nanovdb_SOURCE_DIR}/nanovdb")
target_compile_definitions(Example_VolumeDensityBake PRIVATE NANOVDB_USE_ZIP)
target_link_libraries(Example_VolumeDensityBake PUBLIC Foundation_GPUScene PRIVATE ${volume_zlib})
if(MSVC)
    target_compile_options(Example_VolumeDensityBake PRIVATE /EHsc /Zc:__cplusplus)
else()
    target_compile_options(Example_VolumeDensityBake PRIVATE -fexceptions)
endif()
target_link_libraries(ExampleRenderer_Volume PRIVATE Example_VolumeDensityBake)
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(VolumeBake VolumeBake.cpp)
    target_link_libraries(VolumeBake PRIVATE Example_VolumeDensityBake)
endif()

if (FOUNDATION_WITH_JOLT_EXAMPLES) 
    set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
    set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
    set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
    set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
    set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
    set(USE_ASSERTS OFF CACHE BOOL "" FORCE)
    set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
    set(CPP_RTTI_ENABLED OFF CACHE BOOL "" FORCE)

    FetchContent_MakeAvailable(JoltPhysics)

    add_library(Example_Jolt STATIC
        Jolt/JoltPhysicsWorld.cpp
        Jolt/JoltGPUScene.cpp)
    target_include_directories(Example_Jolt PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${JoltPhysics_SOURCE_DIR}/..)
    target_link_libraries(Example_Jolt PUBLIC Example_Common Jolt Example_Renderer)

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
