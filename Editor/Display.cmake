include_guard(GLOBAL)
include(slangc_compile)
slangc_compile(Shader_EditorDisplay SOURCE "${CMAKE_CURRENT_LIST_DIR}/Shaders/EditorDisplay.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}" INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders")
slangc_compile(Shader_EditorMatcap SOURCE "${CMAKE_CURRENT_LIST_DIR}/Shaders/EditorDisplay.slang"
    OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "EditorMatcap"
    INCLUDE_DIRS "${FOUNDATION_ROOT_DIR}/Source/Renderer/Shaders" DEFINES EDITOR_MATCAP=1)
