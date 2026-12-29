cmake_minimum_required(VERSION 3.20)

project(AlteredBeastPC
    VERSION 0.1.0
    DESCRIPTION "Port Nativo de PC para Altered Beast (Europe) [PS2 / SLES_530.24]"
    LANGUAGES C CXX
)

# ==============================================================================
# Padrão C++20 obrigatório
# ==============================================================================
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ==============================================================================
# SDL2 via FetchContent (release-2.30.0)
# ==============================================================================
include(FetchContent)

# Prefere linkagem estática para a camada de controle SDL2 (DualSense/DS4/Xbox)
set(SDL_SHARED OFF CACHE BOOL "Build shared SDL2 library" FORCE)
set(SDL_STATIC ON CACHE BOOL "Build static SDL2 library" FORCE)
set(SDL_TEST OFF CACHE BOOL "Build SDL2 test programs" FORCE)
set(SDL_TEST_ENABLED_BY_DEFAULT OFF CACHE BOOL "Disable SDL2 tests" FORCE)

FetchContent_Declare(
    SDL2
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-2.30.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(SDL2)

# ==============================================================================
# Coleta de arquivos-fonte do runtime próprio e do código gerado pelo PS2Recomp
# ==============================================================================
file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/*.cpp"
)

file(GLOB RUNTIME_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/*.hpp"
)

file(GLOB_RECURSE GENERATED_ALL_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/*.cpp"
)

# Separa register_functions.cpp dos demais .cpp gerados para garantir a
# inicialização estática da tabela de funções sem ser descartada pelo linker.
set(GENERATED_REGISTER_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/register_functions.cpp")
set(GENERATED_FUNC_SOURCES ${GENERATED_ALL_SOURCES})
if(EXISTS "${GENERATED_REGISTER_CPP}")
    list(REMOVE_ITEM GENERATED_FUNC_SOURCES "${GENERATED_REGISTER_CPP}")
else()
    set(GENERATED_REGISTER_CPP "")
endif()

# ==============================================================================
# Integração com PS2Recomp (ps2xRuntime + ps2xIOP + raylib + FFmpeg)
# ==============================================================================
set(PS2RECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/tools/PS2Recomp")
set(PS2RECOMP_BUILD "${PS2RECOMP_ROOT}/build")
set(PS2RECOMP_RUNTIME_LIB "${PS2RECOMP_BUILD}/ps2xRuntime/Release/ps2_runtime.lib")
set(PS2RECOMP_IOP_LIB "${PS2RECOMP_BUILD}/ps2xIOP/Release/ps2_iop.lib")
set(PS2RECOMP_RAYLIB_LIB "${PS2RECOMP_BUILD}/_deps/raylib-build/raylib/Release/raylib.lib")
set(PS2RECOMP_FFMPEG_BIN "${PS2RECOMP_BUILD}/ThirdParty/ffmpeg-prefix/src/ffmpeg_external/bin")

set(HAS_PS2RECOMP_RUNTIME OFF)
if(GENERATED_ALL_SOURCES AND EXISTS "${PS2RECOMP_RUNTIME_LIB}" AND EXISTS "${PS2RECOMP_IOP_LIB}" AND EXISTS "${PS2RECOMP_RAYLIB_LIB}")
    set(HAS_PS2RECOMP_RUNTIME ON)
    message(STATUS "AlteredBeastPC: integrando ps2_runtime pré-compilado de ${PS2RECOMP_BUILD}")
endif()

# ==============================================================================
# Biblioteca estática para os arquivos gerados (com Unity Build + PCH)
# ==============================================================================
if(HAS_PS2RECOMP_RUNTIME AND GENERATED_FUNC_SOURCES)
    list(LENGTH GENERATED_FUNC_SOURCES GENERATED_COUNT)
    message(STATUS "AlteredBeastPC: compilando ${GENERATED_COUNT} funções recompiladas (Unity Build + PCH).")

    add_library(AlteredBeastGenerated STATIC ${GENERATED_FUNC_SOURCES})

    set_target_properties(AlteredBeastGenerated PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_BATCH_SIZE 24
    )

    # Isola arquivos gerados muito grandes (> 400 KB) fora do Unity Build e evita
    # gargalo quadrático do otimizador /O2 do MSVC em funções gigantes com switch-case.
    foreach(_gen_src IN LISTS GENERATED_FUNC_SOURCES)
        file(SIZE "${_gen_src}" _gen_size)
        if(_gen_size GREATER 1572864)
            set_source_files_properties("${_gen_src}" PROPERTIES
                SKIP_UNITY_BUILD_INCLUSION TRUE
                COMPILE_OPTIONS "/Od"
            )
        elseif(_gen_size GREATER 409600)
            set_source_files_properties("${_gen_src}" PROPERTIES
                SKIP_UNITY_BUILD_INCLUSION TRUE
                COMPILE_OPTIONS "/O1"
            )
        endif()
    endforeach()

    target_include_directories(AlteredBeastGenerated PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include"
        "${PS2RECOMP_ROOT}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_ROOT}/ps2xIOP/include"
    )

    target_compile_definitions(AlteredBeastGenerated PRIVATE
        PS2_RUNTIME_LOGS=0
        PS2X_ENABLE_IOP_RPC_TRACE=0
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )

    # Precompiled Header compartilhado acelera drasticamente a compilação de 6.600+ funções
    target_precompile_headers(AlteredBeastGenerated PRIVATE
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/ps2_recompiled_functions.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/ps2_recompiled_stubs.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h"
    )

    if(MSVC)
        # /MP paraleliza cl.exe em todos os núcleos; /O2 otimiza para velocidade nas funções recompiladas
        target_compile_options(AlteredBeastGenerated PRIVATE /MP /O2 /W0 /bigobj /FS /utf-8)
    endif()
endif()

# Biblioteca separada para os métodos extras de vtables/callbacks indiretos (src/generated_extra/)
file(GLOB GENERATED_EXTRA_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_extra/vfn_*.cpp"
)
if(HAS_PS2RECOMP_RUNTIME AND GENERATED_EXTRA_SOURCES)
    list(LENGTH GENERATED_EXTRA_SOURCES EXTRA_COUNT)
    message(STATUS "AlteredBeastPC: compilando ${EXTRA_COUNT} funções extras de vtables (Unity Build + PCH).")

    add_library(AlteredBeastExtra STATIC ${GENERATED_EXTRA_SOURCES})
    set_target_properties(AlteredBeastExtra PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_BATCH_SIZE 48
    )
    target_include_directories(AlteredBeastExtra PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_extra"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include"
        "${PS2RECOMP_ROOT}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_ROOT}/ps2xIOP/include"
    )
    target_compile_definitions(AlteredBeastExtra PRIVATE
        PS2_RUNTIME_LOGS=0
        PS2X_ENABLE_IOP_RPC_TRACE=0
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    target_precompile_headers(AlteredBeastExtra PRIVATE
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime_macros.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_runtime.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_extra/ab_extra_functions.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/ps2_recompiled_functions.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/ps2_recompiled_stubs.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_syscalls.h"
        "${PS2RECOMP_ROOT}/ps2xRuntime/include/ps2_stubs.h"
    )
    if(MSVC)
        target_compile_options(AlteredBeastExtra PRIVATE /MP /O2 /W0 /bigobj /FS /utf-8)
    endif()
endif()

# ==============================================================================
# Executável principal: AlteredBeastPC.exe
# ==============================================================================
add_executable(AlteredBeastPC
    "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/iso_extractor.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/iso_extractor.h"
    ${RUNTIME_SOURCES}
    ${RUNTIME_HEADERS}
)

if(HAS_PS2RECOMP_RUNTIME AND GENERATED_REGISTER_CPP)
    target_sources(AlteredBeastPC PRIVATE "${GENERATED_REGISTER_CPP}")
    if(MSVC)
        set_source_files_properties("${GENERATED_REGISTER_CPP}" PROPERTIES
            COMPILE_OPTIONS "/Od;/W0;/bigobj;/FS"
        )
    endif()
endif()

# Inclui os construtores globais C++ (.ctors em 0x005D4100..0x005D7A60) se gerados
set(GENERATED_CTORS_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_ctors/ab_ctors.cpp")
if(HAS_PS2RECOMP_RUNTIME AND EXISTS "${GENERATED_CTORS_CPP}")
    target_sources(AlteredBeastPC PRIVATE "${GENERATED_CTORS_CPP}")
    target_include_directories(AlteredBeastPC PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_ctors")
    target_compile_definitions(AlteredBeastPC PRIVATE ALTERED_BEAST_HAS_CTORS=1)
    if(MSVC)
        set_source_files_properties("${GENERATED_CTORS_CPP}" PROPERTIES
            COMPILE_OPTIONS "/O1;/W0;/bigobj;/FS"
        )
    endif()
endif()

set_target_properties(AlteredBeastPC PROPERTIES
    OUTPUT_NAME "AlteredBeastPC"
)

target_include_directories(AlteredBeastPC PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime"
    "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/generated"
)

# Usa main() padrão com SDL_SetMainReady() para manter console/CLI consistente
target_compile_definitions(AlteredBeastPC PRIVATE
    SDL_MAIN_HANDLED
)

if(HAS_PS2RECOMP_RUNTIME)
    target_compile_definitions(AlteredBeastPC PRIVATE
        ALTERED_BEAST_HAS_GENERATED_CODE=1
        PS2_RUNTIME_LOGS=1
        PS2X_ENABLE_IOP_RPC_TRACE=1
    )

    target_include_directories(AlteredBeastPC PRIVATE
        "${PS2RECOMP_ROOT}/ps2xRuntime/include"
        "${PS2RECOMP_ROOT}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_ROOT}/ps2xIOP/include"
        "${PS2RECOMP_BUILD}/_deps/raylib-src/src"
        "${PS2RECOMP_BUILD}/_deps/imgui-src"
        "${PS2RECOMP_BUILD}/_deps/rlimgui-src"
    )

    set(IMGUI_SOURCES
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui_draw.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui_tables.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui_widgets.cpp"
        "${PS2RECOMP_BUILD}/_deps/rlimgui-src/rlImGui.cpp"
    )
    target_sources(AlteredBeastPC PRIVATE ${IMGUI_SOURCES})
    if(MSVC)
        set_source_files_properties(${IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS "/W0")
    endif()

    if(TARGET AlteredBeastExtra)
        target_include_directories(AlteredBeastPC PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_extra")
        target_compile_definitions(AlteredBeastPC PRIVATE ALTERED_BEAST_HAS_EXTRA_VTABLES=1)
        target_link_libraries(AlteredBeastPC PRIVATE AlteredBeastExtra)
    endif()

    target_link_libraries(AlteredBeastPC PRIVATE
        AlteredBeastGenerated
        "${PS2RECOMP_RUNTIME_LIB}"
        "${PS2RECOMP_IOP_LIB}"
        "${PS2RECOMP_RAYLIB_LIB}"
        "${PS2RECOMP_FFMPEG_BIN}/avcodec.lib"
        "${PS2RECOMP_FFMPEG_BIN}/avformat.lib"
        "${PS2RECOMP_FFMPEG_BIN}/avutil.lib"
        "${PS2RECOMP_FFMPEG_BIN}/swresample.lib"
        "${PS2RECOMP_FFMPEG_BIN}/swscale.lib"
    )

    if(WIN32)
        target_link_libraries(AlteredBeastPC PRIVATE
            winmm
            opengl32
            gdi32
            bcrypt
            secur32
            ws2_32
            user32
            advapi32
            ole32
            shell32
            pdh
        )

        # Copia DLLs de runtime do FFmpeg para a pasta de saída do AlteredBeastPC.exe
        if(EXISTS "${PS2RECOMP_ROOT}/ps2xRuntime/cmake/CopyFfmpegDlls.cmake" AND EXISTS "${PS2RECOMP_FFMPEG_BIN}")
            add_custom_command(
                TARGET AlteredBeastPC POST_BUILD
                COMMAND "${CMAKE_COMMAND}"
                "-Dsource_dir=${PS2RECOMP_FFMPEG_BIN}"
                "-Ddest_dir=$<TARGET_FILE_DIR:AlteredBeastPC>"
                -P "${PS2RECOMP_ROOT}/ps2xRuntime/cmake/CopyFfmpegDlls.cmake"
                VERBATIM
            )
        endif()
    endif()

    # Mesmo contorno do ps2EntryRunner para símbolos duplicados WinAPI vs raylib no MSVC,
    # pilha de 8 MB e subsistema WINDOWS (GUI-only, sem janela de console!).
    if(MSVC)
        target_link_options(AlteredBeastPC PRIVATE "/FORCE:MULTIPLE" "/STACK:8388608" "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
    endif()
else()
    message(STATUS "AlteredBeastPC: compilando apenas a camada de runtime base (sem código gerado/ps2_runtime).")
    target_compile_definitions(AlteredBeastPC PRIVATE ALTERED_BEAST_HAS_GENERATED_CODE=0)
endif()

# Linkagem com SDL2 (suporta alvo estático ou compartilhado)
if(TARGET SDL2::SDL2-static)
    target_link_libraries(AlteredBeastPC PRIVATE SDL2::SDL2-static)
elseif(TARGET SDL2::SDL2)
    target_link_libraries(AlteredBeastPC PRIVATE SDL2::SDL2)
else()
    message(FATAL_ERROR "Alvo SDL2 não encontrado após FetchContent_MakeAvailable(SDL2).")
endif()

# Opções de compilação recomendadas para nosso próprio código-fonte
if(MSVC)
    target_compile_options(AlteredBeastPC PRIVATE /W4 /utf-8 /permissive- /FS)
    target_compile_definitions(AlteredBeastPC PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(AlteredBeastPC PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ==============================================================================
# Executável Self-Contained do Launcher & Instalador: AlteredBeastLauncher.exe
# ==============================================================================
if(WIN32 AND EXISTS "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui.cpp")
    set(LAUNCHER_IMGUI_SOURCES
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui_draw.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui_tables.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/imgui_widgets.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/backends/imgui_impl_win32.cpp"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/backends/imgui_impl_dx11.cpp"
    )
    add_executable(AlteredBeastLauncher WIN32
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/launcher_main.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/launcher_ui.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/launcher_ui.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/iso_extractor.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/iso_extractor.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/aot_installer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src/aot_installer.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/config_manager.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/mod_installer.cpp"
        ${LAUNCHER_IMGUI_SOURCES}
    )
    set_source_files_properties(${LAUNCHER_IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS "/W0")
    target_include_directories(AlteredBeastLauncher PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/launcher/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime"
        "${CMAKE_CURRENT_BINARY_DIR}/_deps/sdl2-src/include"
        "${CMAKE_CURRENT_BINARY_DIR}/_deps/sdl2-build/include"
        "${PS2RECOMP_BUILD}/_deps/imgui-src"
        "${PS2RECOMP_BUILD}/_deps/imgui-src/backends"
    )
    target_compile_definitions(AlteredBeastLauncher PRIVATE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(AlteredBeastLauncher PRIVATE
        d3d11
        dxgi
        dwmapi
        windowscodecs
        ole32
        shell32
        comdlg32
        user32
        gdi32
    )
    if(MSVC)
        target_compile_options(AlteredBeastLauncher PRIVATE /W4 /utf-8 /FS)
        target_link_options(AlteredBeastLauncher PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
    endif()
    add_custom_command(
        TARGET AlteredBeastLauncher POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:AlteredBeastLauncher>"
            "${CMAKE_CURRENT_SOURCE_DIR}/launcher/AlteredBeastLauncher.exe"
        VERBATIM
    )
endif()
