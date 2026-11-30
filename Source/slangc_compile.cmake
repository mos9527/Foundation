find_program(SLANGC_EXECUTABLE
    NAMES slangc
    PATHS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
    NO_CMAKE_FIND_ROOT_PATH
    DOC "Host Slang compiler executable"
)

if(NOT SLANGC_EXECUTABLE)
    message(FATAL_ERROR "slangc not found!")
endif()
# Compiles a single .slang file to SPIR-V using slangc
# Dependencies are accounted for using a depfile
function(slangc_compile TARGET)
    set(options)
    set(oneValueArgs SOURCE OUTPUT_DIR OUTPUT_NAME)
    set(multiValueArgs DEFINES INCLUDE_DIRS CAPABILITIES)
    cmake_parse_arguments(ARG "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    get_filename_component(SOURCE_FILENAME ${ARG_SOURCE} NAME_WE)
    if(NOT ARG_OUTPUT_NAME)
        set(ARG_OUTPUT_NAME ${SOURCE_FILENAME})
    endif()

    set(OUTPUT_FILENAME "${ARG_OUTPUT_DIR}/${ARG_OUTPUT_NAME}.spv")
    set(OUTPUT_DEPNAME "${OUTPUT_FILENAME}.d")
    # https://www.khronos.org/assets/uploads/developers/presentations/Vulkan_BOF_Using_Slang_with_Vulkan_SIGG24.pdf
    # https://shader-slang.org/slang/user-guide/spirv-target-specific.html
    # https://shader-slang.org/docs/coming-from-hlsl/
    set(SLANGC_ARGS
            "${ARG_SOURCE}"
            -o "${OUTPUT_FILENAME}"
            -target spirv
            -profile spirv_1_6
            -matrix-layout-column-major
            -fvk-use-entrypoint-name
            -fvk-use-scalar-layout # Dense packing
            -depfile "${OUTPUT_DEPNAME}"
            -g # Debug info
            -Wno-30081 # Ignore "implicit conversion not recommended"
            -Wno-39001 # Ignore "explicit binding overlap"
            -Wno-41000 # Ignore "unreachable code detected"
            -Wno-41012 # Ignore "profile implicitly upgraded"
            -Wno-41018 # Ignore "returning without initializing out parameter"
            -Wno-41024 # Ignore "comma operator used in expression"
    )
    foreach(DEFINE ${ARG_DEFINES})
        list(APPEND SLANGC_ARGS -D${DEFINE})
    endforeach()
    foreach(CAPABILITY ${ARG_CAPABILITIES})
        list(APPEND SLANGC_ARGS -capability ${CAPABILITY})
    endforeach()
    foreach(INCLUDE_DIR ${ARG_INCLUDE_DIRS})
        list(APPEND SLANGC_ARGS -I "${INCLUDE_DIR}")
    endforeach()

    add_custom_command(
            OUTPUT  "${OUTPUT_FILENAME}"
            COMMAND ${SLANGC_EXECUTABLE} ${SLANGC_ARGS}
            DEPENDS "${ARG_SOURCE}"
            COMMENT "${SOURCE_FILENAME}.slang -> ${OUTPUT_FILENAME}"
            DEPFILE "${OUTPUT_DEPNAME}"
            VERBATIM
    )
    add_custom_target(${TARGET} ALL DEPENDS ${OUTPUT_FILENAME})
endfunction()
