cmake_minimum_required(VERSION 3.26)

find_package(Git REQUIRED)
message(STATUS "** Git found: ${GIT_EXECUTABLE} (version ${GIT_VERSION_STRING})")

include(FetchContent)

FetchContent_Declare(
    VulkanMemoryAllocator
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG        v3.3.0
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    SPIRV-Headers
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers
    GIT_TAG        vulkan-sdk-1.4.321.0
    GIT_SHALLOW TRUE
)

# Foundation only uses SDL for windowing + Vulkan surface. Disable every
# subsystem we don't touch so SDL's per-subsystem platform probes (DirectX,
# WASAPI, HIDAPI, OpenGL/EGL/GLX, Media Foundation, ...) are skipped at
# configure time. Keep VIDEO (mouse/keyboard arrive via video events);
# SDL_VULKAN is auto-enabled because VIDEO is on.
if (ANDROID)
    # Android's SDLActivity.java explicitly calls System.loadLibrary("SDL3");
    # We must build it as a shared library so libSDL3.so is packaged into the APK.
    set(SDL_SHARED               ON  CACHE BOOL "" FORCE)
    set(SDL_STATIC               OFF CACHE BOOL "" FORCE)
else()
    set(SDL_SHARED               OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC               ON  CACHE BOOL "" FORCE)
endif()
set(SDL_TEST_LIBRARY         OFF CACHE BOOL "" FORCE)
set(SDL_TESTS                OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL              OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL_TESTS        OFF CACHE BOOL "" FORCE)
set(SDL_DISABLE_INSTALL      ON  CACHE BOOL "" FORCE)
set(SDL_DISABLE_INSTALL_DOCS ON  CACHE BOOL "" FORCE)

set(SDL_RENDER  OFF CACHE BOOL "" FORCE)   # we render via Vulkan ourselves
set(SDL_GPU     OFF CACHE BOOL "" FORCE)   # ditto
set(SDL_OPENGL  OFF CACHE BOOL "" FORCE)
set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
set(SDL_DIRECTX OFF CACHE BOOL "" FORCE)   # kills D3D/WASAPI SDK probes on Windows
set(SDL_AUDIO   ON CACHE BOOL "" FORCE)    # LTO should help strip the rest...
set(SDL_CAMERA  ON CACHE BOOL "" FORCE)
set(SDL_JOYSTICK ON CACHE BOOL "" FORCE)
set(SDL_HAPTIC  ON CACHE BOOL "" FORCE)
set(SDL_HIDAPI  ON CACHE BOOL "" FORCE)
set(SDL_POWER   OFF CACHE BOOL "" FORCE)
set(SDL_SENSOR  OFF CACHE BOOL "" FORCE)
set(SDL_DIALOG  ON CACHE BOOL "" FORCE)    # native file open/save dialogs

FetchContent_Declare(
    SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.2.26
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(SDL3)

if (ANDROID)
    # Copy SDL3 Java sources to the Android project so Gradle can find them
    file(COPY "${sdl3_SOURCE_DIR}/android-project/app/src/main/java/org"
         DESTINATION "${FOUNDATION_ROOT_DIR}/Android/app/src/main/java")
endif()

FetchContent_Declare(
    glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG        1.0.1
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    tracy
    GIT_REPOSITORY https://github.com/wolfpld/tracy.git
    GIT_TAG v0.13.1
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    mimalloc
    GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
    GIT_TAG v3.1.5
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    fmt
    GIT_REPOSITORY https://github.com/fmtlib/fmt.git
    GIT_TAG 12.1.0
    GIT_SHALLOW TRUE
    PATCH_COMMAND  
        ${GIT_EXECUTABLE} reset --hard
        COMMAND ${GIT_EXECUTABLE} clean -fdx
        COMMAND ${GIT_EXECUTABLE} apply --ignore-whitespace ${CMAKE_CURRENT_LIST_DIR}/fmt.patch
)

FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_SHALLOW TRUE
)

add_library(cgltf INTERFACE)
target_include_directories(cgltf INTERFACE "${CMAKE_CURRENT_LIST_DIR}")

# Keep the per-atlas thread budget patch in sync in existing build trees.
set(xatlas_patch "${CMAKE_CURRENT_LIST_DIR}/xatlas-threads.patch")
file(SHA256 "${xatlas_patch}" xatlas_patch_hash)
set(xatlas_build_patch "${CMAKE_CURRENT_BINARY_DIR}/xatlas-${xatlas_patch_hash}.patch")
configure_file("${xatlas_patch}" "${xatlas_build_patch}" COPYONLY)
FetchContent_Declare(
    xatlas
    GIT_REPOSITORY https://github.com/jpcy/xatlas.git
    GIT_TAG f700c7790aaa030e794b52ba7791a05c085faf0c
    PATCH_COMMAND
        "${GIT_EXECUTABLE}" restore --source=HEAD -- source/xatlas/xatlas.cpp source/xatlas/xatlas.h
        COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace "${xatlas_build_patch}"
)

FetchContent_Declare(
    meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG a6ecc73c094bdd5d09644f9286bbf25134853679
    PATCH_COMMAND  
        ${GIT_EXECUTABLE} reset --hard
        COMMAND ${GIT_EXECUTABLE} clean -fdx
        COMMAND ${GIT_EXECUTABLE} apply --ignore-whitespace ${CMAKE_CURRENT_LIST_DIR}/meshoptimizer.clod.patch
)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui
    GIT_TAG v1.92.7-docking
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    lz4
    GIT_REPOSITORY https://github.com/lz4/lz4
    GIT_TAG v1.10.0
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    bc7enc
    GIT_REPOSITORY https://github.com/richgel999/bc7enc
    GIT_TAG f66c2e489b07138f2673a2fb3d27c1aa1d565c48
    PATCH_COMMAND
        ${GIT_EXECUTABLE} checkout HEAD -- bc7enc.c
        COMMAND ${GIT_EXECUTABLE} apply --ignore-whitespace ${CMAKE_CURRENT_LIST_DIR}/bc7enc-opaque-alpha.patch
)

FetchContent_Declare(
    argh
    GIT_REPOSITORY https://github.com/adishavit/argh.git
    GIT_TAG v1.3.2
    GIT_SHALLOW TRUE
    PATCH_COMMAND  
        ${GIT_EXECUTABLE} reset --hard
        COMMAND ${GIT_EXECUTABLE} clean -fdx
        COMMAND ${GIT_EXECUTABLE} apply --ignore-whitespace ${CMAKE_CURRENT_LIST_DIR}/argh.patch
)

# Shared by Editor Play and the optional renderer physics example.
FetchContent_Declare(
    JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.6.0
    SOURCE_SUBDIR "Build"
    GIT_SHALLOW TRUE
)
