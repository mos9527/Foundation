FetchContent_MakeAvailable(lz4)
add_library(Foundation_ResourceData STATIC
    Mesh.cpp Texture.cpp Serialization.cpp Precompute.cpp ProbeVolume.cpp Lightmap.cpp
    "${lz4_SOURCE_DIR}/lib/lz4.c" "${lz4_SOURCE_DIR}/lib/xxhash.c")
target_link_libraries(Foundation_ResourceData PUBLIC Foundation_Core Foundation_Math Foundation_RHICore)
target_include_directories(Foundation_ResourceData PUBLIC .. PRIVATE "${lz4_SOURCE_DIR}/lib")
