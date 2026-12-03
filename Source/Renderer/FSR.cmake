include(FetchContent)
# An updated patch gets a pristine extraction of the same hash-verified archive.
set(fsr_patch "${FOUNDATION_ROOT_DIR}/ThirdParty/fidelityfx-upscaler.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${fsr_patch}")
file(SHA256 "${fsr_patch}" fsr_patch_hash)
string(SUBSTRING "${fsr_patch_hash}" 0 12 fsr_patch_id)
FetchContent_Declare(fidelityfx
    URL https://codeload.github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tar.gz/refs/tags/v1.1.4
    URL_HASH SHA256=25c46398a656150397597f78d44bf7cb445e9e177dd116b309bbfdf50d50cc9f
    SOURCE_DIR "${FETCHCONTENT_BASE_DIR}/fidelityfx-${fsr_patch_id}-src"
    SOURCE_SUBDIR source_only
    PATCH_COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${FETCHCONTENT_BASE_DIR}"
        "${GIT_EXECUTABLE}" apply --ignore-whitespace "${fsr_patch}")
FetchContent_MakeAvailable(fidelityfx)
set(fsr_sdk "${fidelityfx_SOURCE_DIR}/sdk")
add_library(Foundation_FSRHost STATIC
    "${fsr_sdk}/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp"
    "${fsr_sdk}/src/shared/ffx_object_management.cpp"
    "${fsr_sdk}/src/shared/ffx_message.cpp"
    "${fsr_sdk}/src/shared/ffx_assert.cpp")
target_include_directories(Foundation_FSRHost SYSTEM PUBLIC "${fsr_sdk}/include" PRIVATE "${fsr_sdk}/src/shared")
configure_file("${fidelityfx_SOURCE_DIR}/LICENSE.txt" "${DERIVED_DATA_DIR}/Licenses/FidelityFX.txt" COPYONLY)
