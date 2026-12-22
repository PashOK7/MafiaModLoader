# One set of shaders and provider options for both retail and engine hosts.
function(mml_upscaler_front target)
    get_filename_component(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    set(mods "${root}/mods/examples")
    target_sources(${target} PRIVATE "${mods}/fsr/fsr.cpp" "${mods}/dlss_nr/dlss_nr.cpp")
    mml_shaders(${target} antialiasing "${mods}/antialiasing"
        ../fsr/fsr.hlsl:FsrPrepare:ps_5_0 ../fsr/fsr.hlsl:FsrComposite:ps_5_0
        ../dlss_nr/dlss_nr.hlsl:PsPrepare:ps_5_0 ../dlss_nr/dlss_nr.hlsl:PsComposite:ps_5_0
        ../dlss_nr/dlss_nr.hlsl:PsDebug:ps_5_0 ../dlss_nr/dlss_nr.hlsl:PsCopyIn:ps_5_0
        ../dlss_nr/dlss_nr.hlsl:PsCopyScene:ps_5_0 ../dlss_nr/dlss_nr.hlsl:PsBlend:ps_5_0
        ../dlss_nr/dlss_nr.hlsl:PsMvecIn:ps_5_0)
    target_compile_definitions(${target} PRIVATE MML_ANTIALIASING_COMBINED)
    target_include_directories(${target} PRIVATE "${root}/third_party/json")
    target_link_libraries(${target} PRIVATE d3d11)
endfunction()

function(mml_upscaler_side target fsr ngx)
    get_filename_component(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    set(deps "${root}/third_party/_deps")
    target_compile_definitions(${target} PRIVATE MML_ANTIALIASING_COMBINED)
    if(fsr)
        target_sources(${target} PRIVATE "${root}/mods/examples/fsr/fsr64.cpp")
        target_compile_definitions(${target} PRIVATE MML_ANTIALIASING_FSR)
        target_include_directories(${target} PRIVATE "${deps}/fsr/Kits/FidelityFX/api/include"
            "${deps}/fsr/Kits/FidelityFX/upscalers/include")
        target_link_libraries(${target} PRIVATE d3d12)
    endif()
    if(ngx)
        target_sources(${target} PRIVATE "${root}/mods/examples/dlss_nr/dlss_nr64.cpp")
        target_compile_definitions(${target} PRIVATE MML_ANTIALIASING_DLSS)
        target_include_directories(${target} PRIVATE "${deps}/ngx/include" "${deps}/vulkan" "${root}/third_party/json")
        target_link_libraries(${target} PRIVATE "${deps}/ngx/lib/nvsdk_ngx_s.lib" version)
    endif()
endfunction()
