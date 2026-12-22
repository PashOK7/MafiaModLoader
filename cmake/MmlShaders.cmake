# ---- shaders compiled in a mod's build: fxc (shader model 5 and lower: Direct3D 9 to 11) or dxc (6 and up:
# Direct3D 12), both from the Windows SDK this build uses
cmake_host_system_information(RESULT kits QUERY WINDOWS_REGISTRY
    "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots" VALUE KitsRoot10 VIEW BOTH)
if(NOT kits)
    set(kits "C:/Program Files (x86)/Windows Kits/10")
endif()
set(MML_SDK_BIN "${kits}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
find_program(MML_FXC fxc HINTS ${MML_SDK_BIN} NO_DEFAULT_PATH)
find_program(MML_FXC fxc)
find_program(MML_DXC dxc HINTS ${MML_SDK_BIN} NO_DEFAULT_PATH)
find_program(MML_DXC dxc)

# mml_shaders(<target> <tag> <dir> <file>:<entry>:<profile>[:<name>] ...): each entry point compiled at build time
# (optimised, warnings as errors) into a header `shaders/<name>.h` of the target's, its bytecode as `k<name>[]`
# (fxc: const BYTE, so <windows.h> first; dxc: const unsigned char). <file> is relative to <dir>; the SDK's
# sdk/include is on the include path (`#include "mml/gfx/frame.hlsli"`); a change to the file or to any .hlsli
# in its active preprocessor include graph compiles it again. Optimization is bounded;
# a repeated timeout with identical inputs fails before starting the optimizer again.
set(MML_SHADER_TIMEOUT 60 CACHE STRING "Maximum seconds per optimized shader (positive, never unlimited)")
function(mml_shaders target tag dir)
    get_filename_component(mml_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    set(gen ${CMAKE_BINARY_DIR}/shaders/${tag})
    set(headers)
    foreach(spec ${ARGN})
        string(REPLACE ":" ";" parts "${spec}")
        list(LENGTH parts n)
        if(n LESS 3)
            message(FATAL_ERROR "${tag} SHADERS ${spec}: <file>:<entry>:<profile>[:<name>]")
        endif()
        list(GET parts 0 file)
        list(GET parts 1 entry)
        list(GET parts 2 profile)
        set(language_args)
        if(n GREATER 4)
            list(GET parts 4 language_version)
            list(APPEND language_args --hlsl-version ${language_version})
        endif()
        set(name ${entry})
        if(n GREATER 3)
            list(GET parts 3 name)
        endif()
        cmake_path(ABSOLUTE_PATH file BASE_DIRECTORY ${dir} NORMALIZE OUTPUT_VARIABLE src)
        cmake_path(GET src PARENT_PATH srcdir)
        set(out ${gen}/shaders/${name}.h)
        set(depfile ${out}.d)
        set(sdkinc ${mml_source}/sdk/include)
        if(profile MATCHES "_6_")
            if(NOT MML_DXC)
                message(FATAL_ERROR "${tag}: ${profile} needs dxc (the Windows SDK's), not found")
            endif()
            set(compiler ${MML_DXC})
            set(kind dxc)
        else()
            if(NOT MML_FXC)
                message(FATAL_ERROR "${tag}: ${profile} needs fxc (the Windows SDK's), not found")
            endif()
            set(compiler ${MML_FXC})
            set(kind fxc)
        endif()
        add_custom_command(OUTPUT ${out}
            COMMAND ${Python3_EXECUTABLE} ${mml_source}/tools/compile_shader.py
                --compiler ${compiler} --kind ${kind} --source ${src} --entry ${entry}
                --profile ${profile} --name ${name} --output ${out} --depfile ${depfile}
                --include ${srcdir} --include ${sdkinc} --timeout ${MML_SHADER_TIMEOUT} ${language_args}
            DEPENDS ${src} ${mml_source}/tools/compile_shader.py DEPFILE ${depfile}
            COMMENT "${tag}: ${file} ${entry} (${profile}; limit ${MML_SHADER_TIMEOUT}s)" VERBATIM)
        # Compile one entry explicitly before requesting the whole mod. This target
        # neither builds unrelated shader entries nor runs the mod's C++/link steps.
        add_custom_target(${target}_shader_${name} DEPENDS ${out})
        list(APPEND headers ${out})
    endforeach()
    target_sources(${target} PRIVATE ${headers})
    target_include_directories(${target} PRIVATE ${gen})
endfunction()

function(mml_host_shaders target)
    get_filename_component(mml_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    # the loader's own shaders (host/gfx.cpp: the graphics bridge)
    mml_shaders(${target} host ${mml_source}/host/shaders
        bridge9.hlsl:VsQuad:vs_3_0 bridge9.hlsl:PsDepth:ps_3_0 bridge9.hlsl:PsComposite:ps_3_0
        bridge9.hlsl:VsMotion:vs_3_0 bridge9.hlsl:VsMotionSkin:vs_3_0 bridge9.hlsl:PsMotion:ps_3_0 bridge9.hlsl:PsMotionAll:ps_3_0 bridge9.hlsl:PsGamma:ps_3_0
        bridge11.hlsl:VsFullScreen:vs_5_0 bridge11.hlsl:PsStretch:ps_5_0 bridge11.hlsl:PsPreComposite:ps_5_0
        bridge11.hlsl:PsPreTemporal:ps_5_0 bridge11.hlsl:PsUpDepth:ps_5_0 bridge11.hlsl:PsUpMotion:ps_5_0
        skin9.hlsl:VsSkin:vs_3_0 skin9.hlsl:PsSkin:ps_3_0 skin9.hlsl:VsSkinDepth:vs_3_0 skin9.hlsl:VsSkinMotion:vs_3_0
        sun_shadow9.hlsl:VsSunShadow:vs_3_0 sun_shadow9.hlsl:PsSunShadow:ps_3_0
        shadow_receivers11.hlsl:CsShadowReceivers:cs_5_0
        mesh_shadow9.hlsl:VsMeshShadow:vs_3_0 mesh_shadow9.hlsl:PsMeshShadow:ps_3_0)
endfunction()
