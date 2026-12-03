# Compile the patched AMD HLSL entry points with Slang.
set(fsr_headers "${fsr_sdk}/include/FidelityFX/gpu/fsr3upscaler")
foreach(pass IN ITEMS prepare_inputs luma_pyramid shading_change_pyramid shading_change
                      prepare_reactivity luma_instability accumulate)
    slangc_compile("Shader_FSR_${pass}"
        SOURCE "${fsr_sdk}/src/backends/dx12/shaders/fsr3upscaler/ffx_fsr3upscaler_${pass}_pass.hlsl"
        OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "FSR_${pass}"
        INCLUDE_DIRS "${fsr_sdk}/include/FidelityFX/gpu" "${fsr_headers}"
        DEFINES FFX_GPU=1 FFX_HLSL=1 FFX_HLSL_SM=60 FFX_HALF=0
            FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT=1 FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH=1
            FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1 FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS=0
            FFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2 FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE=0
            FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=0 FFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1
            FFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0 FFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0
            FFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0
        COMPILE_OPTIONS -lang slang -profile cs_6_0 -entry CS -O3 -g1 -fvk-use-dx-layout
            -default-image-format-unknown -fvk-t-shift 0 all -fvk-u-shift 20 all -fvk-b-shift 40 all -fvk-s-shift 45 all
            -Wno-15400 -Wno-15205)
    add_dependencies(Foundation_Shaders "Shader_FSR_${pass}")
endforeach()
