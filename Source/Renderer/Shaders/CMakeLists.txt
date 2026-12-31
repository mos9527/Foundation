include(slangc_compile)
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)

file(GLOB SLANG_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/*.slang")

add_custom_target(Foundation_Shaders)
if(FOUNDATION_WITH_FSR)
    include(FSR.cmake)
endif()
if(FOUNDATION_WITH_NRD)
    include("${CMAKE_CURRENT_LIST_DIR}/NRD.cmake")
    add_dependencies(Foundation_Shaders Foundation_NRDShaders)
endif()
foreach(SlangFile IN LISTS SLANG_FILES)
    get_filename_component(ShaderName ${SlangFile} NAME_WE)
    # Skipping files starting with 'I' because apparently those are includes now
    # .slangi sounds even worse. I'll keep it this way then.
    if(ShaderName MATCHES "^I" OR ShaderName STREQUAL "NEE-AT" OR (ShaderName MATCHES "^ECSPT(Remodulate|LightingInputs)$" AND NOT FOUNDATION_WITH_NRD))
        continue()
    endif()
    set(ShaderCapabilities
            SPV_GOOGLE_user_type
            spvDerivativeControl
            spvImageQuery
            spvImageGatherExtended
            spvSparseResidency
            spvMinLod
            spvFragmentFullyCoveredEXT
            spvGroupNonUniformBallot
            spvGroupNonUniformArithmetic
            spvRayQueryKHR
            # spvShaderInvocationReorderEXT (sigh)
            spvShaderInvocationReorderNV
    )
    set(PathtracerDefines)
    set(ShaderIncludes)
    set(ShaderDefines)
    set(PrimitiveInput)
    if (ShaderName STREQUAL "EPSVisibility")
        set(PrimitiveInput PER_PRIMITIVE_INPUT 4)
    endif()
    if (ShaderName MATCHES "^ECSMaterial(Classify|Resolve)$")
        slangc_compile("Shader_${ShaderName}_Check"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Check"
            CAPABILITIES ${ShaderCapabilities} DEFINES MATERIAL_CHECK=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Check")
    endif()
    if (ShaderName STREQUAL "ECSMaterialResolve")
        slangc_compile(Shader_ECSMaterialResolve_Unlit
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ECSMaterialResolve_Unlit"
            CAPABILITIES ${ShaderCapabilities} DEFINES MATERIAL_UNLIT=1)
        slangc_compile(Shader_ECSMaterialResolve_UnlitCheck
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ECSMaterialResolve_UnlitCheck"
            CAPABILITIES ${ShaderCapabilities} DEFINES MATERIAL_UNLIT=1 MATERIAL_CHECK=1)
        add_dependencies(Foundation_Shaders Shader_ECSMaterialResolve_Unlit Shader_ECSMaterialResolve_UnlitCheck)
    endif()
    if (ShaderName MATCHES "^(EMSBasic|EPSVisibility)$")
        slangc_compile("Shader_${ShaderName}_Masked"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Masked"
            CAPABILITIES ${ShaderCapabilities} DEFINES RASTER_MASKED=1 ${PrimitiveInput})
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Masked")
    endif()
    if (ShaderName MATCHES "^(ECSCullInstances|ECSCullMeshlets|EMSBasic)$")
        slangc_compile("Shader_${ShaderName}_Queue"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Queue"
            CAPABILITIES ${ShaderCapabilities} DEFINES RASTER_QUEUE=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Queue")
    endif()
    if (ShaderName STREQUAL "ECSQueueOrder")
        slangc_compile(Shader_ECSQueueCompact
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ECSQueueCompact"
            CAPABILITIES ${ShaderCapabilities} DEFINES QUEUE_COMPACT=1)
        add_dependencies(Foundation_Shaders Shader_ECSQueueCompact)
    endif()
    if (ShaderName STREQUAL "ECSOITResolve")
        foreach(layer IN ITEMS "" _Add _Reduced _AddReduced)
            foreach(output IN ITEMS "" _Color _Transmission _Transmission_Color)
                if (NOT layer AND NOT output)
                    continue() # Default shader is built below.
                endif()
                set(name "${ShaderName}${layer}${output}")
                set(defines)
                if (layer MATCHES "Add")
                    list(APPEND defines OIT_ADDITIVE=1)
                endif()
                if (layer MATCHES "Reduced")
                    list(APPEND defines OIT_REDUCED=1)
                endif()
                if (output MATCHES "Transmission")
                    list(APPEND defines OIT_TRANSMISSION=1)
                endif()
                if (output MATCHES "Color")
                    list(APPEND defines RASTER_SCENE_COLOR=1)
                endif()
                slangc_compile("Shader_${name}"
                    SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${name}"
                    DEFINES ${defines})
                add_dependencies(Foundation_Shaders "Shader_${name}")
            endforeach()
        endforeach()
    endif()
    if (ShaderName STREQUAL "ETransparency")
        slangc_compile("Shader_ETransparency_Splat"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ETransparency_Splat"
            DEFINES OIT_SPLAT=1 OIT_FOG=0 OIT_GRID=0 OIT_RT=0)
        add_dependencies(Foundation_Shaders "Shader_ETransparency_Splat")
        slangc_compile(Shader_ETransparency_Pick
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ETransparency_Pick"
            DEFINES OIT_PICK=1 OIT_SPLAT=0 OIT_FOG=0 OIT_GRID=0 OIT_RT=0)
        add_dependencies(Foundation_Shaders Shader_ETransparency_Pick)
        slangc_compile(Shader_ETransparency_Depth
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ETransparency_Depth"
            DEFINES OIT_DEPTH_ONLY=1 OIT_SPLAT=0 OIT_FOG=0 OIT_GRID=0 OIT_RT=0)
        add_dependencies(Foundation_Shaders Shader_ETransparency_Depth)
        foreach(mode IN ITEMS Transparency Transmission)
            set(defines OIT_FRONT=1 OIT_SPLAT=0 OIT_FOG=0 OIT_GRID=0 OIT_RT=0)
            if (mode STREQUAL "Transmission")
                list(APPEND defines TRANSMISSION=1)
            endif()
            slangc_compile(Shader_ETransparency_Front_${mode}
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ETransparency_Front_${mode}"
                DEFINES ${defines} PER_PRIMITIVE_INPUT 6)
            add_dependencies(Foundation_Shaders Shader_ETransparency_Front_${mode})
        endforeach()
        foreach(mode IN ITEMS Forward AVBOIT AVBOITAdd Transmission)
            set(variants Normal Capture Match Full Back)
            set(layerDefines OIT_SPLAT=0)
            if (mode MATCHES "^AVBOIT")
                list(APPEND variants Reduced)
                list(APPEND layerDefines OIT_GRID=1)
                if (mode STREQUAL "AVBOITAdd")
                    list(APPEND layerDefines OIT_ADDITIVE=1)
                endif()
            else()
                list(APPEND layerDefines OIT_GRID=0)
            endif()
            if (mode STREQUAL "Transmission")
                list(APPEND layerDefines TRANSMISSION=1)
            endif()
            foreach(fog 0 1)
                foreach(rt 0 1)
                    foreach(probes 0 1)
                        foreach(kind IN LISTS variants)
                            set(variant "ETransparency_${mode}_${fog}${rt}${probes}_${kind}")
                            set(defines ${layerDefines} OIT_FOG=${fog} OIT_RT=${rt})
                            if (probes)
                                list(APPEND defines RASTER_PROBES=1)
                            endif()
                            if (kind STREQUAL "Reduced")
                                list(APPEND defines OIT_REDUCED=1)
                            elseif (kind STREQUAL "Back")
                                list(APPEND defines OIT_BACK=1)
                            elseif (kind STREQUAL "Full")
                                list(APPEND defines OIT_FULL=1)
                            elseif (kind STREQUAL "Match")
                                list(APPEND defines OIT_MATCH=1)
                            elseif (kind STREQUAL "Capture")
                                list(APPEND defines OIT_CAPTURE=1)
                            endif()
                            set(PrimitiveInput)
                            if (kind MATCHES "^(Match|Full|Capture)$")
                                set(PrimitiveInput PER_PRIMITIVE_INPUT 6)
                            endif()
                            slangc_compile("Shader_${variant}"
                                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${variant}"
                                CAPABILITIES ${ShaderCapabilities} DEFINES ${defines} ${PrimitiveInput})
                            add_dependencies(Foundation_Shaders "Shader_${variant}")
                        endforeach()
                    endforeach()
                endforeach()
            endforeach()
        endforeach()
        continue()
    endif()
    if (ShaderName STREQUAL "ECSProbeTrace")
        list(APPEND ShaderDefines PROBE_STAGE_GATHER=1 PROBE_GATHER_ONLY=1)
        slangc_compile("Shader_${ShaderName}_Setup"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Setup"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_SETUP=1)
        slangc_compile("Shader_${ShaderName}_Cache"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Cache"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_CACHE=1 PROBE_CACHE_ONLY=1)
        slangc_compile("Shader_${ShaderName}_Reflection"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Reflection"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_REFLECTION=1 PROBE_GATHER_ONLY=1 PROBE_NO_CACHE=1)
        slangc_compile("Shader_${ShaderName}_Receiver"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Receiver"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_RECEIVER=1 PROBE_RECEIVER=1)
        slangc_compile("Shader_${ShaderName}_Guide"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Guide"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_GATHER=1 PROBE_GATHER_ONLY=1 PROBE_GUIDE=1)
        slangc_compile("Shader_${ShaderName}_Transport"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Transport"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_GATHER=1 PROBE_GATHER_ONLY=1 PROBE_GUIDE=1 PROBE_GUIDE_TRAIN=1)
        slangc_compile("Shader_${ShaderName}_Relit"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Relit"
            CAPABILITIES ${ShaderCapabilities} DEFINES PROBE_STAGE_GATHER=1 PROBE_GATHER_ONLY=1 PROBE_GUIDE=1 PROBE_GUIDE_TRAIN=1 PROBE_RELIGHT=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Setup" "Shader_${ShaderName}_Cache"
                         "Shader_${ShaderName}_Reflection" "Shader_${ShaderName}_Receiver"
                         "Shader_${ShaderName}_Guide" "Shader_${ShaderName}_Transport"
                         "Shader_${ShaderName}_Relit")
    endif()
    if (ShaderName STREQUAL "ECSLightmap")
        slangc_compile("Shader_${ShaderName}_Guided"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Guided"
            CAPABILITIES ${ShaderCapabilities} DEFINES LIGHTMAP_GUIDE=1)
        slangc_compile("Shader_${ShaderName}_Feedback"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Feedback"
            CAPABILITIES ${ShaderCapabilities} DEFINES LIGHTMAP_GUIDE=1 LIGHTMAP_FEEDBACK=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Guided" "Shader_${ShaderName}_Feedback")
    endif()
    if (ShaderName STREQUAL "ECSFrontDirect")
        list(APPEND ShaderDefines OIT_FULL=1 OIT_RT=0)
        slangc_compile(Shader_ECSFrontDirect_RT
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ECSFrontDirect_RT"
            CAPABILITIES ${ShaderCapabilities} DEFINES OIT_FULL=1 OIT_RT=1)
        add_dependencies(Foundation_Shaders Shader_ECSFrontDirect_RT)
    endif()
    if (ShaderName STREQUAL "ECSRasterDirect")
        foreach(policy IN ITEMS Full Cutout Opaque Force Skip)
            foreach(variant IN ITEMS Base BVH Observations BVH_Observations)
                set(name "${ShaderName}")
                set(defines)
                if (NOT variant STREQUAL "Base")
                    string(APPEND name "_${variant}")
                endif()
                if (variant MATCHES "BVH")
                    list(APPEND defines RASTER_LIGHT_BVH=1)
                endif()
                if (variant MATCHES "Observations")
                    list(APPEND defines RASTER_OBSERVATIONS=1)
                endif()
                if (NOT policy STREQUAL "Full")
                    string(APPEND name "_${policy}")
                    string(TOUPPER "${policy}" key)
                    list(APPEND defines SHADOW_${key}=1)
                elseif (variant STREQUAL "Base")
                    continue() # Default shader is built below.
                endif()
                slangc_compile("Shader_${name}"
                    SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${name}"
                    CAPABILITIES ${ShaderCapabilities} DEFINES ${defines})
                add_dependencies(Foundation_Shaders "Shader_${name}")
            endforeach()
        endforeach()
    endif()
    if (ShaderName STREQUAL "ECSFroxelPT")
        slangc_compile("Shader_ECSFroxelPT_Ambient"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ECSFroxelPT_Ambient"
            CAPABILITIES ${ShaderCapabilities} DEFINES FOG_AMBIENT=1)
        add_dependencies(Foundation_Shaders Shader_ECSFroxelPT_Ambient)
    endif()
    if (ShaderName STREQUAL "ECSFroxelLight")
        # Only the sampled BVH variants need the tree and light index bindings.
        foreach(variant APV BVH BVH_APV)
            set(name "ECSFroxelLight_${variant}")
            set(defines)
            if (variant MATCHES "APV")
                list(APPEND defines FOG_PROBES=1)
            endif()
            if (variant MATCHES "BVH")
                list(APPEND defines FOG_LIGHT_BVH=1)
            endif()
            slangc_compile("Shader_${name}"
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${name}"
                CAPABILITIES ${ShaderCapabilities} DEFINES FOG_RT_SHADOWS=1 ${defines})
            slangc_compile("Shader_${name}_NoRT"
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${name}_NoRT"
                DEFINES FOG_RT_SHADOWS=0 ${defines})
            add_dependencies(Foundation_Shaders "Shader_${name}" "Shader_${name}_NoRT")
        endforeach()
    endif()
    if (ShaderName STREQUAL "ECSFogVolume" OR ShaderName STREQUAL "ECSFroxelLight")
        list(APPEND ShaderDefines FOG_RT_SHADOWS=1)
        slangc_compile("Shader_${ShaderName}_NoRT"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_NoRT"
            DEFINES FOG_RT_SHADOWS=0)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_NoRT")
    endif()
    if (ShaderName STREQUAL "ECSFogVolume")
        slangc_compile("Shader_${ShaderName}_Scaled"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Scaled"
            CAPABILITIES ${ShaderCapabilities} DEFINES FOG_RT_SHADOWS=1 FOG_SCALED=1)
        slangc_compile("Shader_${ShaderName}_NoRT_Scaled"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_NoRT_Scaled"
            DEFINES FOG_RT_SHADOWS=0 FOG_SCALED=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Scaled" "Shader_${ShaderName}_NoRT_Scaled")
    endif()
    if (ShaderName MATCHES "^ECSRasterScreen(Resolve|Compose)$")
        slangc_compile("Shader_${ShaderName}_Scaled"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Scaled"
            CAPABILITIES ${ShaderCapabilities} INCLUDE_DIRS ${ShaderIncludes} DEFINES RASTER_SCALED=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Scaled")
    endif()
    if (FOUNDATION_WITH_NRD AND ShaderName STREQUAL "ECSRasterScreenResolve")
        foreach(variant IN ITEMS Guides Guides_Scaled Guides_Single Guides_Single_Scaled)
            set(guideDefines RASTER_RELAX_GUIDES=1)
            if (variant MATCHES "_Single")
                list(APPEND guideDefines RASTER_SINGLE_SIGNAL=1)
            endif()
            if (variant MATCHES "_Scaled$")
                list(APPEND guideDefines RASTER_SCALED=1)
            endif()
            slangc_compile("Shader_${ShaderName}_${variant}"
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_${variant}"
                CAPABILITIES ${ShaderCapabilities} INCLUDE_DIRS "${nrd_SOURCE_DIR}/Shaders" DEFINES ${guideDefines})
            add_dependencies(Foundation_Shaders "Shader_${ShaderName}_${variant}")
        endforeach()
    endif()
    if (ShaderName STREQUAL "ECSRasterScreenCompose")
        foreach(variant IN ITEMS Color Color_Scaled DIRECT DIRECT_Color
                                 Fog Fog_Scaled Color_Fog Color_Fog_Scaled DIRECT_Fog DIRECT_Color_Fog)
            set(composeDefines)
            if (variant MATCHES "Color")
                list(APPEND composeDefines RASTER_SCENE_COLOR=1)
            endif()
            if (variant MATCHES "Fog")
                list(APPEND composeDefines RASTER_FOG=1)
            endif()
            if (variant MATCHES "Scaled")
                list(APPEND composeDefines RASTER_SCALED=1)
            endif()
            if (variant MATCHES "DIRECT")
                list(APPEND composeDefines RASTER_DIRECT_COMPOSE=1)
            endif()
            slangc_compile("Shader_${ShaderName}_${variant}"
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_${variant}"
                CAPABILITIES ${ShaderCapabilities} DEFINES ${composeDefines})
            add_dependencies(Foundation_Shaders "Shader_${ShaderName}_${variant}")
        endforeach()
    endif()
    if (ShaderName STREQUAL "ECSPTLightingInputs" OR ShaderName STREQUAL "ECSPTRemodulate")
        slangc_compile("Shader_${ShaderName}_Reduced"
            SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_Reduced"
            CAPABILITIES ${ShaderCapabilities} INCLUDE_DIRS "${nrd_SOURCE_DIR}/Shaders" DEFINES PT_REDUCE_GUIDES=1)
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_Reduced")
    endif()
    if (ShaderName STREQUAL "EPathTracingRealtime")
        if(FOUNDATION_WITH_NRD)
            list(APPEND ShaderIncludes "${nrd_SOURCE_DIR}/Shaders")
            list(APPEND PathtracerDefines PT_WITH_NRD=1)
        endif()
        list(APPEND ShaderDefines ${PathtracerDefines} "SHARC_QUERY=1")
    endif()
    slangc_compile(
            "Shader_${ShaderName}"
            SOURCE          "${SlangFile}"
            OUTPUT_DIR      "${SHADER_BUILD_DIR}"
            CAPABILITIES    ${ShaderCapabilities}
            INCLUDE_DIRS    ${ShaderIncludes}
            DEFINES         ${ShaderDefines}
            ${PrimitiveInput}
    )
    # Optional descriptors must be compiled out: shader reflection runs before Vulkan specialization.
    if (ShaderName STREQUAL "ECSLighting")
        foreach(variant IN ITEMS Reflections Base Specular Fog ProbesFog ProbesExactFog
                Probes ProbesGI ProbesGIReflections
                ProbesExact ProbesGIExact ProbesGIReflectionsExact)
            set(lightingDefines)
            if (variant MATCHES "^Probes")
                list(APPEND lightingDefines RASTER_PROBES=1)
            endif()
            if (variant MATCHES "Fog$")
                list(APPEND lightingDefines RASTER_FOG=1)
            endif()
            if (variant MATCHES "GI")
                list(APPEND lightingDefines RASTER_PROBE_GI=1)
            endif()
            if (variant MATCHES "Exact")
                list(APPEND lightingDefines PROBE_EXACT=1)
            endif()
            if (variant MATCHES "Reflections")
                list(APPEND lightingDefines RASTER_REFLECTIONS=1)
            endif()
            if (variant MATCHES "^Base")
                list(APPEND lightingDefines RASTER_BASE_ONLY=1)
            endif()
            if (variant STREQUAL "Specular")
                list(APPEND lightingDefines RASTER_BASE_ONLY=1 RASTER_SPECULAR_ONLY=1)
            endif()
            slangc_compile("Shader_ECSLighting_${variant}"
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "ECSLighting_${variant}"
                CAPABILITIES ${ShaderCapabilities} DEFINES ${lightingDefines})
            add_dependencies(Foundation_Shaders "Shader_ECSLighting_${variant}")
        endforeach()
    endif()
    # Variants (Yes, in CMake.)
    if (ShaderName STREQUAL "EPathTracingProgressive")
        foreach(variant IN ITEMS Volume Volume_SER)
            set(volumeDefines PT_VOLUMES=1)
            if (variant STREQUAL "Volume_SER")
                list(APPEND volumeDefines USE_SER=1)
            endif()
            slangc_compile("Shader_${ShaderName}_${variant}"
                SOURCE "${SlangFile}" OUTPUT_DIR "${SHADER_BUILD_DIR}" OUTPUT_NAME "${ShaderName}_${variant}"
                DEBUG_INFO -g1 CAPABILITIES ${ShaderCapabilities} DEFINES ${volumeDefines})
            add_dependencies(Foundation_Shaders "Shader_${ShaderName}_${variant}")
        endforeach()
    endif()
    # SER is a special case since it's always there in the IR - and some drivers (Lavapipe) doesn't understand it.
    # Avoid emitting them in the first place with a macro guard.
    if (ShaderName STREQUAL "EPathTracingProgressive" OR ShaderName STREQUAL "EPathTracingRealtime")
        slangc_compile(
                "Shader_${ShaderName}_SER"
                SOURCE          "${SlangFile}"
                OUTPUT_DIR      "${SHADER_BUILD_DIR}"
                OUTPUT_NAME     "${ShaderName}_SER"
                CAPABILITIES    ${ShaderCapabilities}
                INCLUDE_DIRS    ${ShaderIncludes}
                DEFINES         ${ShaderDefines} "USE_SER=1"
        )
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_SER")
    endif()
    if (ShaderName STREQUAL "EPathTracingRealtime")
        slangc_compile(
                "Shader_${ShaderName}_NoSHARC"
                SOURCE          "${SlangFile}"
                OUTPUT_DIR      "${SHADER_BUILD_DIR}"
                OUTPUT_NAME     "${ShaderName}_NoSHARC"
                CAPABILITIES    ${ShaderCapabilities}
                INCLUDE_DIRS    ${ShaderIncludes}
                DEFINES         ${PathtracerDefines}
        )
        slangc_compile(
                "Shader_${ShaderName}_NoSHARC_SER"
                SOURCE          "${SlangFile}"
                OUTPUT_DIR      "${SHADER_BUILD_DIR}"
                OUTPUT_NAME     "${ShaderName}_NoSHARC_SER"
                CAPABILITIES    ${ShaderCapabilities}
                INCLUDE_DIRS    ${ShaderIncludes}
                DEFINES         ${PathtracerDefines} "USE_SER=1"
        )
        slangc_compile(
                "Shader_${ShaderName}_SHARC_Update"
                SOURCE          "${SlangFile}"
                OUTPUT_DIR      "${SHADER_BUILD_DIR}"
                OUTPUT_NAME     "${ShaderName}_SHARC_Update"
                CAPABILITIES    ${ShaderCapabilities}
                DEFINES         "SHARC_UPDATE=1"
        )
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_NoSHARC")
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_NoSHARC_SER")
        add_dependencies(Foundation_Shaders "Shader_${ShaderName}_SHARC_Update")
    endif()
    add_dependencies(Foundation_Shaders "Shader_${ShaderName}")
endforeach()
