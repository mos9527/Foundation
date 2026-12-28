cmake_minimum_required(VERSION 3.26)

include(slangc_compile)
set(nrd_available OFF)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.30)
    set(nrd_available ON)
endif()
option(FOUNDATION_WITH_NRD "Build NVIDIA NRD for realtime path tracing and raster indirect lighting" ${nrd_available})
if(FOUNDATION_WITH_NRD)
    if(NOT nrd_available)
        message(FATAL_ERROR "NVIDIA NRD requires CMake 3.30+")
    endif()
    set(NRD_STATIC_LIBRARY ON)
    set(NRD_EMBEDS_SPIRV_SHADERS OFF)
    set(NRD_NORMAL_ENCODING 2) # R10G10B10A2_UNORM, for RELAX normal/roughness guides
    set(NRD_EMBEDS_DXIL_SHADERS OFF)
    set(NRD_EMBEDS_DXBC_SHADERS OFF)
    set(NRD_SUPPORTS_QUAD_INTRINSICS OFF)
    set(NRD_SUPPORTS_CHECKERBOARD ON)
    # Changing the patch must also rerun FetchContent's patch step in an existing build.
    set(nrd_patch "${FOUNDATION_ROOT_DIR}/ThirdParty/nrd-slang.patch")
    file(SHA256 "${nrd_patch}" nrd_patch_hash)
    set(nrd_build_patch "${CMAKE_CURRENT_BINARY_DIR}/nrd-${nrd_patch_hash}.patch")
    configure_file("${nrd_patch}" "${nrd_build_patch}" COPYONLY)
    FetchContent_Declare(nrd
        GIT_REPOSITORY https://github.com/NVIDIA-RTX/NRD.git
        GIT_TAG v4.18.0
        GIT_SHALLOW TRUE
        PATCH_COMMAND
            "${GIT_EXECUTABLE}" restore --source=HEAD -- CMakeLists.txt Shaders/NRD.hlsli Source/InstanceImpl.h Source/InstanceImpl.cpp
            COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace "${nrd_build_patch}"
    )
    FetchContent_MakeAvailable(nrd)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"
       AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(X86|x64)$")
        # MathLib's SSE4.1 fallback still uses SSE3 intrinsics.
        target_compile_options(NRD PRIVATE /clang:-msse3)
    endif()
    set_target_properties(NRD PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${nrd_BINARY_DIR}")
    configure_file("${nrd_SOURCE_DIR}/LICENSE.txt" "${DERIVED_DATA_DIR}/Licenses/NRD.txt" COPYONLY)
else()
    message(STATUS "Realtime path tracing uses raw AOVs (FOUNDATION_WITH_NRD=OFF)")
endif()

option(FOUNDATION_WITH_FSR "Build FidelityFX temporal upscaling" ON)
if(FOUNDATION_WITH_FSR)
    include(FSR.cmake)
endif()
add_subdirectory(Shaders)
add_library(Foundation_GPUScene STATIC
    GPUScene/GPUScene.cpp
    GPUScene/SceneTables.cpp
    GPUScene/Probes.cpp
    GPUScene/Geometry.cpp
    GPUScene/StaticMeshLOD.cpp
    GPUScene/Textures.cpp
    GPUScene/TextureStreaming.cpp
    GPUScene/Uploads.cpp
    GPUScene/Dynamic.cpp
    GPUScene/AccelerationStructures.cpp
    GeometryMotion.cpp
    FogVolume.cpp
    Froxel/Grid.cpp
    LightBVH.cpp
    Postprocess.cpp
    PostprocessStack.cpp
    MotionBlur.cpp
    Renderer.cpp
)
target_link_libraries(Foundation_GPUScene PUBLIC
    Foundation_Core
    Foundation_Math
    Foundation_RenderCore
    Foundation_RHICore
    Foundation_ResourceData
)
target_compile_definitions(Foundation_GPUScene PUBLIC FOUNDATION_WITH_FSR=$<BOOL:${FOUNDATION_WITH_FSR}>)
if(FOUNDATION_WITH_FSR)
    target_sources(Foundation_GPUScene PRIVATE FSR.cpp)
    target_link_libraries(Foundation_GPUScene PRIVATE Foundation_FSRHost)
endif()
target_include_directories(Foundation_GPUScene PUBLIC
    ..
)
add_library(Foundation_Rasterizer STATIC
    Rasterizer.cpp
    Rasterizer/DrawQueue.cpp
    Rasterizer/MaterialBins.cpp
    Rasterizer/Transparency.cpp
    Rasterizer/FrontLayer.cpp
    Rasterizer/GTAO.cpp
    Rasterizer/ProbeBake.cpp
    Rasterizer/LightmapBake.cpp
    Rasterizer/ProbeLighting.cpp
    Rasterizer/RTScreenLighting.cpp
    Rasterizer/DirectReconstruction.cpp
    Rasterizer/TAA.cpp
)
target_link_libraries(Foundation_Rasterizer PUBLIC
    Foundation_GPUScene
    Foundation_RenderUtils
)
target_compile_definitions(Foundation_Rasterizer PUBLIC FOUNDATION_WITH_NRD=$<BOOL:${FOUNDATION_WITH_NRD}>)
target_include_directories(Foundation_Rasterizer PUBLIC ..)

add_library(Foundation_ProgressivePathtracer STATIC
    ProgressivePathtracer.cpp
)
target_link_libraries(Foundation_ProgressivePathtracer PUBLIC
    Foundation_GPUScene
    Foundation_RenderUtils
)
target_include_directories(Foundation_ProgressivePathtracer PUBLIC ..)

add_library(Foundation_RealtimePathtracer STATIC
    RealtimePathtracer.cpp
)
target_link_libraries(Foundation_RealtimePathtracer PUBLIC
    Foundation_GPUScene
    Foundation_RenderUtils
)
target_compile_definitions(Foundation_RealtimePathtracer PUBLIC FOUNDATION_WITH_NRD=$<BOOL:${FOUNDATION_WITH_NRD}>)
if(FOUNDATION_WITH_NRD)
    add_library(Foundation_RELAX STATIC PathtracerDenoiser.cpp)
    target_link_libraries(Foundation_RELAX PUBLIC Foundation_GPUScene PRIVATE NRD)
    add_dependencies(Foundation_RELAX Foundation_NRDShaders)
    target_link_libraries(Foundation_RealtimePathtracer PRIVATE Foundation_RELAX)
    target_link_libraries(Foundation_Rasterizer PRIVATE Foundation_RELAX)
endif()
target_include_directories(Foundation_RealtimePathtracer PUBLIC ..)

