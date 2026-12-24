cmake_minimum_required(VERSION 3.20)
project(MewMewRemix C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Code the recompiler made from the player's own copy of the game (never committed). Without it the game runs in
# the interpreter.
set(MEW_GENERATED_DIR "${CMAKE_SOURCE_DIR}/out/generated" CACHE PATH "Recompiled code from psxrecomp")

if (MSVC)
    add_compile_options(/utf-8 /W3 /wd4100 /wd4244 /wd4267 /wd4146 /wd4065)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN _SILENCE_ALL_CXX20_DEPRECATION_WARNINGS)
    if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        add_compile_options(-Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-missing-field-initializers -Wno-unused-function -Wno-macro-redefined -Wno-deprecated-declarations)
    endif()
endif()

# SDL 3.4.20 (zlib license, thirdparty/SDL/LICENSE.txt): the window, sound and controllers of every kind.
foreach (option SDL_SHARED SDL_TEST_LIBRARY SDL_TESTS SDL_EXAMPLES SDL_INSTALL SDL_GPU SDL_RENDER SDL_CAMERA SDL_POWER SDL_DIALOG SDL_TRAY)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
foreach (option SDL_STATIC SDL_VIDEO SDL_AUDIO SDL_JOYSTICK SDL_HAPTIC SDL_HIDAPI SDL_SENSOR)
    set(${option} ON CACHE BOOL "" FORCE)
endforeach()
if (NOT WIN32)
    # Linux (the Steam Deck): the picture goes through SDL's renderer (Vulkan or OpenGL), as Direct3D isn't there.
    set(SDL_RENDER ON CACHE BOOL "" FORCE)
    # X11 only (the copy of SDL here leaves out the Wayland protocol files): the Steam Deck's game mode (gamescope)
    # runs games through X11, and its desktop has XWayland.
    set(SDL_WAYLAND OFF CACHE BOOL "" FORCE)
    if (NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif()
    add_compile_options(-Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-missing-field-initializers
        -Wno-unused-function -Wno-deprecated-declarations)
endif()
add_subdirectory(thirdparty/SDL EXCLUDE_FROM_ALL)

# The recompiler and the tools that read the disc (Setup runs them on Windows).
if (WIN32)
add_executable(psxrecomp
    recompiler/main.cpp
    recompiler/analysis.cpp
    recompiler/codegen.cpp
    common/disc.cpp)
target_include_directories(psxrecomp PRIVATE common)
endif()

# The console: CPU dispatch, interpreter, GTE, hardware, HLE BIOS.
add_library(mewcore STATIC
    common/disc.cpp
    runtime/core/bus.cpp
    runtime/core/dispatch.cpp
    runtime/core/gte.cpp
    runtime/core/interp.cpp
    runtime/core/sched.cpp
    runtime/core/state.cpp
    runtime/hw/cdrom.cpp
    runtime/hw/dma.cpp
    runtime/hw/gpu.cpp
    runtime/hw/hw.cpp
    runtime/hw/mdec.cpp
    runtime/hw/sio.cpp
    runtime/hw/spu.cpp
    runtime/hw/timers.cpp
    runtime/bios/bios.cpp
    runtime/bios/memcard.cpp)
target_include_directories(mewcore PUBLIC runtime common)
if (MSVC)
    target_compile_options(mewcore PRIVATE $<$<NOT:$<CONFIG:Debug>>:/O2>)
endif()

# The recompiled code, if Setup has made it.
file(GLOB MEW_GENERATED_SOURCES "${MEW_GENERATED_DIR}/*.cpp")
if (MEW_GENERATED_SOURCES)
    message(STATUS "Recompiled code: ${MEW_GENERATED_DIR} (${CMAKE_MATCH_COUNT})")
    add_library(mewgenerated STATIC ${MEW_GENERATED_SOURCES})
    target_include_directories(mewgenerated PRIVATE runtime)
    if (NOT MSVC)
        target_compile_options(mewgenerated PRIVATE -Wno-unused-label -Wno-unused-but-set-variable -Wno-unreachable-code)
    endif()
    if (MSVC)
        # Big generated functions: optimize, but skip the slowest passes.
        target_compile_options(mewgenerated PRIVATE $<$<NOT:$<CONFIG:Debug>>:/O2>)
        if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            target_compile_options(mewgenerated PRIVATE -Wno-unused-label -Wno-unused-but-set-variable -Wno-unreachable-code)
        else()
            target_compile_options(mewgenerated PRIVATE /bigobj /wd4102 /wd4702)
        endif()
    endif()
    set(MEW_RECOMP_LIB mewgenerated)
else()
    message(STATUS "No recompiled code yet: the game will run in the interpreter")
    add_library(mewgenerated STATIC runtime/core/no_recomp.cpp)
    target_include_directories(mewgenerated PRIVATE runtime)
    set(MEW_RECOMP_LIB mewgenerated)
endif()

# The program icon: Setup takes it from the player's disc (out/generated/icon.ico); without it there is none. (Linux:
# the game shows assets/icon.png as the window's icon instead.)
set(MEW_ICON_RC "")
if (WIN32)
    set(MEW_ICON_RC ${CMAKE_BINARY_DIR}/game_icon.rc)
endif()
if (EXISTS "${MEW_GENERATED_DIR}/icon.ico")
    file(WRITE "${CMAKE_BINARY_DIR}/game_icon.rc" "1 ICON \"${MEW_GENERATED_DIR}/icon.ico\"
")
else()
    file(WRITE "${CMAKE_BINARY_DIR}/game_icon.rc" "// No icon yet: Setup extracts it from the game.
")
endif()

# The game.
add_executable(MewMew WIN32
    runtime/host/main.cpp
    runtime/host/assets.cpp
    runtime/host/input.cpp
    runtime/host/settings.cpp
    common/controls.cpp
    runtime/host/video.cpp
    runtime/host/backlog.cpp
    runtime/host/ui.cpp
    runtime/host/map.cpp
    runtime/host/options.cpp
    runtime/host/stretch.cpp
    runtime/game/game.cpp
    runtime/game/dialogue.cpp
    runtime/game/battle.cpp
    runtime/game/field.cpp
    runtime/game/font.cpp
    runtime/game/text.cpp
    runtime/game/images.cpp
    ${MEW_ICON_RC})
if (WIN32)
    set(MEW_SYSTEM_LIBS d3d11 dxgi d3dcompiler winmm)
else()
    # Everything but the C library inside the program, so it runs on SteamOS as it is.
    set(MEW_SYSTEM_LIBS -static-libstdc++ -static-libgcc)
endif()
target_link_libraries(MewMew PRIVATE mewcore ${MEW_RECOMP_LIB} SDL3::SDL3-static ${MEW_SYSTEM_LIBS})
target_include_directories(MewMew PRIVATE runtime common)
set_target_properties(MewMew PROPERTIES OUTPUT_NAME "TokyoMewMew")
# A console window as well, for the log, with MEW_CONSOLE.
if (MEW_CONSOLE)
    set_target_properties(MewMew PROPERTIES WIN32_EXECUTABLE OFF)
endif()

# A console build of the same game, for tests and logs.
add_executable(MewMewCli
    runtime/host/main.cpp
    runtime/host/assets.cpp
    runtime/host/input.cpp
    runtime/host/settings.cpp
    common/controls.cpp
    runtime/host/video.cpp
    runtime/host/backlog.cpp
    runtime/host/ui.cpp
    runtime/host/map.cpp
    runtime/host/options.cpp
    runtime/host/stretch.cpp
    runtime/game/game.cpp
    runtime/game/dialogue.cpp
    runtime/game/battle.cpp
    runtime/game/field.cpp
    runtime/game/font.cpp
    runtime/game/text.cpp
    runtime/game/images.cpp)
target_link_libraries(MewMewCli PRIVATE mewcore ${MEW_RECOMP_LIB} SDL3::SDL3-static ${MEW_SYSTEM_LIBS})
target_include_directories(MewMewCli PRIVATE runtime common)
set_target_properties(MewMewCli PROPERTIES OUTPUT_NAME "TokyoMewMewCli")

# The launcher: settings and Play (Windows; on the Steam Deck the game starts from Steam and reads settings.ini).
if (WIN32)
add_executable(MewLauncher WIN32
    launcher/main.cpp
    launcher/remap.cpp
    ui/theme.cpp
    common/disc.cpp
    runtime/host/settings.cpp
    common/controls.cpp
    ${CMAKE_BINARY_DIR}/game_icon.rc)
target_include_directories(MewLauncher PRIVATE ui common runtime)
target_link_libraries(MewLauncher PRIVATE SDL3::SDL3-static comctl32 comdlg32 shell32 ole32 gdiplus msimg32)
set_target_properties(MewLauncher PROPERTIES OUTPUT_NAME "TokyoMewMewLauncher")
endif()

# The English goes next to the game.
add_custom_command(TARGET MewMew POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/translation $<TARGET_FILE_DIR:MewMew>/translation)
