cmake_minimum_required(VERSION 3.26)

# Used by GPUScene serialize/deserialization, the texture pipeline, and the mesh pipeline
FetchContent_MakeAvailable(stb)
FetchContent_MakeAvailable(lz4)
FetchContent_MakeAvailable(bc7enc)
FetchContent_MakeAvailable(meshoptimizer)

# ShaderMake runs DXC on the build host, including when cross-compiling.
find_program(FOUNDATION_NRD_DXC NAMES dxc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
             NO_CMAKE_FIND_ROOT_PATH)
set(nrd_available OFF)
if(FOUNDATION_NRD_DXC AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.30)
    set(nrd_available ON)
endif()
option(FOUNDATION_WITH_NRD "Build NVIDIA NRD for the realtime path tracer" ${nrd_available})
if(FOUNDATION_WITH_NRD)
    if(NOT nrd_available)
        message(FATAL_ERROR "NVIDIA NRD requires CMake 3.30+ and a host dxc with SPIR-V support")
    endif()
    set(SHADERMAKE_DXC_VK_PATH "${FOUNDATION_NRD_DXC}")
    set(NRD_STATIC_LIBRARY ON)
    set(NRD_EMBEDS_SPIRV_SHADERS ON)
    set(NRD_NORMAL_ENCODING 2) # R10G10B10A2_UNORM, as bound by RealtimePathtracer
    set(NRD_EMBEDS_DXIL_SHADERS OFF)
    set(NRD_EMBEDS_DXBC_SHADERS OFF)
    set(NRD_SUPPORTS_QUAD_INTRINSICS OFF)
    set(SHADERMAKE_FIND_DXC OFF)
    set(SHADERMAKE_FIND_FXC OFF)
    set(NRD_SHADERS_PATH "${CMAKE_CURRENT_BINARY_DIR}/NRDShaders")
    FetchContent_Declare(nrd
        GIT_REPOSITORY https://github.com/NVIDIA-RTX/NRD.git
        GIT_TAG v4.18.0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(nrd)
    set_target_properties(NRD PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${nrd_BINARY_DIR}")
    configure_file("${nrd_SOURCE_DIR}/LICENSE.txt" "${DERIVED_DATA_DIR}/Licenses/NRD.txt" COPYONLY)
else()
    message(STATUS "Realtime path tracing uses raw AOVs (FOUNDATION_WITH_NRD=OFF)")
endif()

add_subdirectory(Shaders)
add_library(Foundation_GPUScene STATIC
    
    GPUScene.cpp
    LightBVH.cpp
    Mesh.cpp
    Postprocess.cpp
    Precompute.cpp
    Renderer.cpp
    Serialization.cpp
    Texture.cpp
    "${lz4_SOURCE_DIR}/lib/lz4.c"
    "${lz4_SOURCE_DIR}/lib/xxhash.c"
    "${bc7enc_SOURCE_DIR}/bc7enc.c"
)
target_link_libraries(Foundation_GPUScene PUBLIC
    Foundation_Core
    Foundation_Math
    Foundation_RenderCore
    Foundation_RHICore
    ThirdParty_STB
    meshoptimizer
)
target_include_directories(Foundation_GPUScene PUBLIC
    ..
    "${stb_SOURCE_DIR}"
    "${lz4_SOURCE_DIR}/lib"
    "${bc7enc_SOURCE_DIR}"
    "${meshoptimizer_SOURCE_DIR}/demo"
)
add_library(Foundation_Rasterizer STATIC
    Rasterizer.cpp
    Rasterizer/GTAO.cpp
    Rasterizer/TAA.cpp
)
target_link_libraries(Foundation_Rasterizer PUBLIC
    Foundation_GPUScene
    Foundation_RenderUtils
)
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
    target_sources(Foundation_RealtimePathtracer PRIVATE PathtracerDenoiser.cpp)
    target_link_libraries(Foundation_RealtimePathtracer PRIVATE NRD)
endif()
target_include_directories(Foundation_RealtimePathtracer PUBLIC ..)

