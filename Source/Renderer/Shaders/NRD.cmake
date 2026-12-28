# Read the register shifts from the same NRD configuration that supplies GetLibraryDesc().
get_target_property(nrd_math_dir MathLib SOURCE_DIR)
foreach(register IN ITEMS S B U T)
    get_directory_property(offset DIRECTORY "${nrd_SOURCE_DIR}" DEFINITION SPIRV_${register}REG_OFFSET)
    string(TOLOWER "${register}" reg)
    list(APPEND nrd_binding_shifts "-fvk-${reg}-shift" "${offset}" all)
endforeach()

add_custom_target(Foundation_NRDShaders)
function(compile_nrd_shader pass)
    # NRD's shaderIdentifier is filename|name=value|... in the order supplied by the pass.
    # Use dots for the separators so the asset name is valid on Windows.
    string(JOIN "." asset "NRD_${pass}.cs.hlsl" ${ARGN})
    string(MAKE_C_IDENTIFIER "${asset}" target)
    slangc_compile("Shader_${target}"
        SOURCE "${nrd_SOURCE_DIR}/Shaders/${pass}.cs.hlsl"
        OUTPUT_DIR "${SHADER_BUILD_DIR}"
        OUTPUT_NAME "${asset}"
        INCLUDE_DIRS "${nrd_math_dir}"
        DEFINES NRD_INTERNAL __spirv__ __SLANG__ ${ARGN}
        CAPABILITIES spirv_1_5
        COMPILE_OPTIONS -lang hlsl -unscoped-enum -profile cs_6_0 -entry main -O3
            -fvk-use-dx-layout -default-image-format-unknown -warnings-as-errors all ${nrd_binding_shifts}
    )
    add_dependencies(Foundation_NRDShaders "Shader_${target}")
endfunction()

compile_nrd_shader(RELAX_ClassifyTiles)
compile_nrd_shader(RELAX_Validation)
foreach(signal IN ITEMS BOTH DIFF SPEC)
    set(relax_defines NRD_SIGNAL=NRD_SIGNAL_${signal} NRD_MODE=NRD_MODE_RADIANCE)
    foreach(pass IN ITEMS PrePass TemporalAccumulation HistoryFix HistoryClamping Copy AntiFirefly
                          AtrousSmem Atrous SplitScreen)
        compile_nrd_shader("RELAX_${pass}" ${relax_defines})
    endforeach()
    foreach(mode IN ITEMS 0 1)
        compile_nrd_shader(RELAX_HitDistReconstruction ${relax_defines} MODE_5X5=${mode})
    endforeach()
endforeach()
foreach(mode IN ITEMS 0 1)
    compile_nrd_shader(Clear FLOAT=${mode})
endforeach()
