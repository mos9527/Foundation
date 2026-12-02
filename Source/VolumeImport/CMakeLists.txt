include(FetchContent)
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
add_library(Foundation_VolumeDensityBake STATIC VolumeDensityBake.cpp)
target_include_directories(Foundation_VolumeDensityBake SYSTEM PRIVATE "${nanovdb_SOURCE_DIR}/nanovdb")
target_compile_definitions(Foundation_VolumeDensityBake PRIVATE NANOVDB_USE_ZIP)
target_link_libraries(Foundation_VolumeDensityBake PUBLIC Foundation_GPUScene PRIVATE ${volume_zlib})
if(MSVC)
    # NanoVDB and its input streams report read failures with C++ exceptions.
    # Undo the engine-wide MSVC STL override for this importer and its PCH.
    target_compile_options(Foundation_VolumeDensityBake PRIVATE /EHsc /U_HAS_EXCEPTIONS /Zc:__cplusplus)
else()
    target_compile_options(Foundation_VolumeDensityBake PRIVATE -fexceptions)
endif()
