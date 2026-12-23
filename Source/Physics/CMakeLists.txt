include(FetchContent)
foreach(option IN ITEMS TARGET_UNIT_TESTS TARGET_HELLO_WORLD TARGET_PERFORMANCE_TEST TARGET_SAMPLES TARGET_VIEWER
                        USE_ASSERTS USE_STATIC_MSVC_RUNTIME_LIBRARY CPP_RTTI_ENABLED)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
# The rigid-body solver runs on the CPU. Fresh builds do not need Jolt's compute shader toolchains.
foreach(backend IN ITEMS JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE)
    set(${backend} OFF CACHE BOOL "Enable optional Jolt compute backend")
endforeach()
# Jolt's /fp:fast build on MSVC 19.52 separated the test ragdoll's joint by 19 cm on impact.
# Use Jolt's /fp:precise configuration and propagate its matching defines to native clients.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(CROSS_PLATFORM_DETERMINISTIC ON)
endif()
FetchContent_MakeAvailable(JoltPhysics)
add_library(Foundation_Physics STATIC JoltPhysicsWorld.cpp JoltBodies.cpp JoltConstraints.cpp)
target_link_libraries(Foundation_Physics PUBLIC Foundation_Core Foundation_Math PRIVATE Jolt)

# Opt in to Jolt headers and their matching ABI flags only for native clients.
add_library(Foundation_PhysicsNative INTERFACE)
target_link_libraries(Foundation_PhysicsNative INTERFACE Foundation_Physics Jolt)

if(FOUNDATION_WITH_TESTS AND NOT ANDROID)
    add_executable(PhysicsTests Tests.cpp)
    target_link_libraries(PhysicsTests PRIVATE Foundation_PhysicsNative)
    add_test(NAME PhysicsWorld COMMAND PhysicsTests)
endif()
