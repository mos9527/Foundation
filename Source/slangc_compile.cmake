find_program(SLANGC_EXECUTABLE
    NAMES slangc
    PATHS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
    NO_CMAKE_FIND_ROOT_PATH
    DOC "Host Slang compiler executable"
)

if(NOT SLANGC_EXECUTABLE)
    message(FATAL_ERROR "slangc not found!")
endif()
# Compiles a single shader variant to SPIR-V using slangc
# Dependencies are accounted for using a depfile
function(slangc_compile TARGET)
    set(options)
    set(oneValueArgs SOURCE OUTPUT_DIR OUTPUT_NAME DEBUG_INFO PER_PRIMITIVE_INPUT)
    set(multiValueArgs DEFINES INCLUDE_DIRS CAPABILITIES COMPILE_OPTIONS)
    cmake_parse_arguments(ARG "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    get_filename_component(SOURCE_FILENAME ${ARG_SOURCE} NAME_WE)
    if(NOT ARG_OUTPUT_NAME)
        set(ARG_OUTPUT_NAME ${SOURCE_FILENAME})
    endif()

    set(OUTPUT_FILENAME "${ARG_OUTPUT_DIR}/${ARG_OUTPUT_NAME}.spv")
    set(OUTPUT_DEPNAME "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}.d")
    # https://www.khronos.org/assets/uploads/developers/presentations/Vulkan_BOF_Using_Slang_with_Vulkan_SIGG24.pdf
    # https://shader-slang.org/slang/user-guide/spirv-target-specific.html
    # https://shader-slang.org/docs/coming-from-hlsl/
    if(NOT ARG_DEBUG_INFO)
        set(ARG_DEBUG_INFO -g)
    endif()
    if(NOT ARG_COMPILE_OPTIONS)
        set(ARG_COMPILE_OPTIONS
            -profile spirv_1_6
            -fvk-use-scalar-layout # Dense packing
            ${ARG_DEBUG_INFO}
            -Wno-39001 # Ignore "explicit binding overlap"
            -Wno-41000 # Ignore "unreachable code detected"
            -Wno-41012 # Ignore "profile implicitly upgraded"
            -Wno-41018 # Ignore "returning without initializing out parameter"
            -Wno-41024 # Ignore "comma operator used in expression"
        )
    endif()
    set(SLANGC_ARGS
            ${ARG_COMPILE_OPTIONS}
            "${ARG_SOURCE}"
            -o "${OUTPUT_FILENAME}"
            -target spirv
            -matrix-layout-column-major
            -fvk-use-entrypoint-name
            -depfile "${OUTPUT_DEPNAME}"
            -Wno-30081 # Ignore "implicit conversion not recommended"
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

    set(POST_COMPILE)
    set(POST_DEPENDS)
    if(DEFINED ARG_PER_PRIMITIVE_INPUT)
        # Slang 2026.8 emits PerPrimitiveEXT on the mesh output but only Flat on the fragment input.
        set(POST_DEPENDS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/slangc_per_primitive.py")
        set(POST_COMPILE COMMAND "${Python3_EXECUTABLE}" "${POST_DEPENDS}" "${OUTPUT_FILENAME}" "${ARG_PER_PRIMITIVE_INPUT}")
    endif()
    add_custom_command(
            OUTPUT  "${OUTPUT_FILENAME}"
            COMMAND ${SLANGC_EXECUTABLE} ${SLANGC_ARGS}
            ${POST_COMPILE}
            DEPENDS "${ARG_SOURCE}" ${POST_DEPENDS}
            COMMENT "Compiling ${ARG_OUTPUT_NAME}.spv"
            DEPFILE "${OUTPUT_DEPNAME}"
            VERBATIM
    )
    add_custom_target(${TARGET} ALL DEPENDS ${OUTPUT_FILENAME})
endfunction()
