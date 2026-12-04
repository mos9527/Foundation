include(FetchContent)
foreach(option IN ITEMS TARGET_UNIT_TESTS TARGET_HELLO_WORLD TARGET_PERFORMANCE_TEST TARGET_SAMPLES TARGET_VIEWER
                        USE_ASSERTS USE_STATIC_MSVC_RUNTIME_LIBRARY CPP_RTTI_ENABLED)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
# The rigid-body solver runs on the CPU. Fresh builds do not need Jolt's compute shader toolchains.
foreach(backend IN ITEMS JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE)
    set(${backend} OFF CACHE BOOL "Enable optional Jolt compute backend")
endforeach()
FetchContent_MakeAvailable(JoltPhysics)
add_library(Foundation_Physics STATIC JoltPhysicsWorld.cpp)
target_link_libraries(Foundation_Physics PUBLIC Foundation_Core Foundation_Math PRIVATE Jolt)
