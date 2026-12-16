include_guard(GLOBAL)
include(FetchContent)
FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(nlohmann_json)
configure_file("${nlohmann_json_SOURCE_DIR}/LICENSE.MIT" "${DERIVED_DATA_DIR}/Licenses/nlohmann-json.txt" COPYONLY)
