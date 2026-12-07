# PlayStation Vita (VitaSDK). Configure with the SDK's toolchain and -DPLATFORM=Vita;
# tools/build_vita.sh does it. The game logic is linked in (no Game.suprx).

if(NOT DEFINED ENV{VITASDK})
    message(FATAL_ERROR "VITASDK is not set")
endif()
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(GAME_STATIC ON)
# Revision 2: Sonic Mania Plus's own engine, as the 3DS build (build_3ds.sh), not v5U (Sonic Origins).
set(RETRO_REVISION 2 CACHE STRING "What revision to compile for" FORCE)
# vita_create_self looks for the ELF by the target's name.
set(RETRO_OUTPUT_NAME RetroEngine CACHE STRING "The exported name of the executable." FORCE)
set(RETRO_MOD_LOADER OFF CACHE BOOL "Disable the mod loader" FORCE)
set(RETRO_SUBSYSTEM "SDL2" CACHE STRING "The subsystem to use")

# The 3DS dev tools, render device and updater are not built here.
list(FILTER RETRO_FILES EXCLUDE REGEX "/CTR/")
# ...except the recorded frame (GpuFrame), shared with the 3DS, and the Vita's own GPU renderer and dev hooks.
# Graphics/Vita/VitaRenderDevice.cpp is included by Drawing.cpp.
list(APPEND RETRO_FILES
    RSDKv5/RSDK/Graphics/CTR/GpuFrame.cpp
    RSDKv5/RSDK/Graphics/CTR/GpuScene3D.cpp
    RSDKv5/RSDK/Graphics/Vita/VitaDev.cpp
    RSDKv5/RSDK/Graphics/Vita/VitaGxm.cpp
    RSDKv5/RSDK/Graphics/Vita/GpuRender.cpp
    RSDKv5/RSDK/Dev/Vita/VitaPort.cpp
    RSDKv5/RSDK/Dev/Vita/VitaUi.cpp
)

set(MANIA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/dependencies/Sonic-Mania-Decompilation/SonicMania)
# GameInfo.c (Dev/CTR) reads the run for the pause menu's GAME tab and runs the extras; it is built with the game.
add_library(SonicMania STATIC ${MANIA_DIR}/Game.c ${MANIA_DIR}/Objects/All.c
    ${CMAKE_CURRENT_SOURCE_DIR}/RSDKv5/RSDK/Dev/CTR/GameInfo.c
    ${CMAKE_CURRENT_SOURCE_DIR}/RSDKv5/RSDK/Dev/Vita/TallScreen.c)
target_include_directories(SonicMania PRIVATE ${MANIA_DIR} ${MANIA_DIR}/Objects ${CMAKE_CURRENT_SOURCE_DIR}/RSDKv5/RSDK/Dev/CTR)
target_compile_definitions(SonicMania PRIVATE
    RETRO_REVISION=${RETRO_REVISION}
    RETRO_USE_MOD_LOADER=0
    RETRO_MOD_LOADER_VER=${RETRO_MOD_LOADER_VER}
    GAME_INCLUDE_EDITOR=0
    MANIA_PREPLUS=0
    MANIA_FIRST_RELEASE=0
    GAME_VERSION=6
    SCREEN_XMAX=2176
    PORT_TALL_SCREEN=1
)
target_compile_options(SonicMania PRIVATE -O3 -fsigned-char -Wno-everything)

add_executable(RetroEngine ${RETRO_FILES})
target_include_directories(RetroEngine PRIVATE ${MANIA_DIR} "$ENV{VITASDK}/arm-vita-eabi/include/SDL2")
target_compile_options(RetroEngine PRIVATE -O3 -fsigned-char)
target_compile_definitions(RetroEngine PRIVATE BASE_PATH="ux0:data/SonicMania/")
# The pixel-perfect scalings draw the stages up to 960x544 (OPTIONS > SCALING). The game shares the engine's screen
# structure, whose frame buffer is SCREEN_XMAX x SCREEN_YSIZE (240): a SCREEN_XMAX of 2176 makes room for 960x544 and
# keeps the structure the same on both sides without touching the game's code (both targets get it).
target_compile_definitions(RetroEngine PRIVATE SCREEN_XMAX=2176 SCREEN_YMAX=544)

# libtheora's decoder with its NEON assembly (tools/vita/build-libtheora.sh) when built; VitaSDK's has C code only
set(VITA_THEORADEC theoradec)
if(EXISTS ${CMAKE_SOURCE_DIR}/.deps/vita/lib/libtheoradec.a)
    set(VITA_THEORADEC ${CMAKE_SOURCE_DIR}/.deps/vita/lib/libtheoradec.a)
    message(STATUS "Vita: libtheoradec with NEON from .deps/vita")
endif()

target_link_libraries(RetroEngine
    SonicMania
    SDL2
    ${VITA_THEORADEC}
    vorbisfile
    vorbis
    ogg
    SceDisplay_stub
    SceCtrl_stub
    SceAudio_stub
    SceAudioIn_stub
    SceSysmodule_stub
    SceGxm_stub
    SceShaccCg_stub_weak
    SceCommonDialog_stub
    SceAppUtil_stub
    SceTouch_stub
    SceRtc_stub
    ScePvf_stub
    SceHid_stub
    SceMotion_stub
    ScePower_stub
    SceIme_stub
    SceKernelDmacMgr_stub
    pthread
    m
)

set(VITA_TITLE_ID "SMNA00001" CACHE STRING "Title ID")
set(VITA_TITLE_NAME "Sonic Mania" CACHE STRING "Title name")
set(VITA_VERSION "00.10" CACHE STRING "Title version (XX.YY)")
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d PARENTAL_LEVEL=1 -d ATTRIBUTE2=12")

vita_create_self(eboot.bin RetroEngine UNSAFE)

# The shader programs compiled on a console (vita/shaders, named by their source's hash): shipped as app0:shaders/,
# so players need no shader compiler. A changed shader source has a new hash: run the build once on a console with
# ur0:data/libshacccg.suprx and copy ux0:data/SonicMania/shaders/ back here (docs/vita.md).
file(GLOB VITA_SHADERS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/vita/shaders ${CMAKE_CURRENT_SOURCE_DIR}/vita/shaders/*.gxp)
set(VITA_SHADER_FILES)
foreach(shader ${VITA_SHADERS})
    list(APPEND VITA_SHADER_FILES FILE ${CMAKE_CURRENT_SOURCE_DIR}/vita/shaders/${shader} shaders/${shader})
endforeach()

vita_create_vpk(SonicMania.vpk ${VITA_TITLE_ID} eboot.bin
    VERSION ${VITA_VERSION}
    NAME ${VITA_TITLE_NAME}
    ${VITA_SHADER_FILES}
)
