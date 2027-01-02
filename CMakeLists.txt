cmake_minimum_required(VERSION 3.16)
project(TypingOfTheDead C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Compiler flags
if(MSVC)
    add_compile_options(/W3 /fp:fast /MP)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    # Recompiled SH-4 code leans on wrapping integer arithmetic and on reading
    # floats as integers, and the game compares against NaN: no -ffast-math,
    # no strict aliasing.
    add_compile_options(-Wall -Wextra -O2 -fno-strict-aliasing -fwrapv)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_compile_options(-g -O0)
    endif()
endif()

# Logs any recompiled function that returns with a callee-saved register
# changed - i.e. a missing entry point. Off by default, it is not cheap.
option(ABI_CHECK "Check callee-saved registers across indirect calls" OFF)
if(ABI_CHECK)
    add_compile_definitions(DCRECOMP_ABI_CHECK)
endif()

# ========== dcrecomp framework (patched copy in dcrecomp/) ==========
set(DCRECOMP_EXTERNAL_BACKEND ON CACHE BOOL "" FORCE)
add_subdirectory(dcrecomp)

# ========== Recompiled game code ==========
file(GLOB GAME_SOURCES src/game/game_code_*.c)

if(GAME_SOURCES)
    list(APPEND GAME_SOURCES src/game/dispatch_table.c)
    list(APPEND GAME_SOURCES src/game/game_stubs.c)

    # Split into batches for parallel compilation
    set(GAME_LIBS)
    set(BATCH_SIZE 6)
    list(LENGTH GAME_SOURCES GAME_SOURCE_COUNT)
    math(EXPR NUM_BATCHES "(${GAME_SOURCE_COUNT} + ${BATCH_SIZE} - 1) / ${BATCH_SIZE}")

    set(idx 0)
    foreach(batch_num RANGE 0 ${NUM_BATCHES})
        set(BATCH_SOURCES)
        foreach(i RANGE 1 ${BATCH_SIZE})
            if(idx LESS GAME_SOURCE_COUNT)
                list(GET GAME_SOURCES ${idx} src)
                list(APPEND BATCH_SOURCES ${src})
                math(EXPR idx "${idx} + 1")
            endif()
        endforeach()
        if(BATCH_SOURCES)
            set(lib_name totd_game_${batch_num})
            add_library(${lib_name} STATIC ${BATCH_SOURCES})
            target_include_directories(${lib_name} PRIVATE
                ${CMAKE_SOURCE_DIR}/include
                ${DCRECOMP_INCLUDE_DIR}
            )
            if(MSVC)
                target_compile_options(${lib_name} PRIVATE /O1 /Zi)
            else()
                # generated code: thousands of unused labels and variables
                target_compile_options(${lib_name} PRIVATE -O1 -w)
            endif()
            list(APPEND GAME_LIBS ${lib_name})
        endif()
    endforeach()
    message(STATUS "Game source files: ${GAME_SOURCE_COUNT}")
else()
    message(STATUS "No recompiled game code yet - building bootstrap only")
    set(GAME_LIBS)
    set(GAME_SOURCE_COUNT 0)
endif()

# ========== Main executable ==========
# Portable: the game's boot code, renderer, input, settings, mixer, word packs.
set(TOTD_SOURCES src/main.c src/gfx.c src/audio.c src/sh4_verify.c src/wordpack.c src/accents.c src/menu_soft.c)

# Platform layer (src/plat.h).
if(WIN32)
    set(TOTD_BACKEND "Win32 (window, WGL, waveOut)")
    list(APPEND TOTD_SOURCES src/plat_win32.c src/audio_win32.c)
    set(TOTD_PLATFORM_LIBS opengl32 gdi32 user32 winmm shell32)
else()
    # Linux (experimental): SDL2 for the window, OpenGL context, keyboard and
    # sound if its development package is installed, otherwise a headless
    # build that runs the game with no picture and no sound device.
    # -DTOTD_HEADLESS=ON forces the headless build.
    option(TOTD_HEADLESS "Build without window, graphics or sound device" OFF)
    set(TOTD_SDL2 OFF)
    if(NOT TOTD_HEADLESS)
        find_package(SDL2 QUIET CONFIG)
        if(NOT SDL2_FOUND)
            find_package(SDL2 QUIET)
        endif()
        if(SDL2_FOUND)
            set(TOTD_SDL2 ON)
        endif()
    endif()
    find_package(Threads REQUIRED)
    list(APPEND TOTD_SOURCES src/plat_posix.c)
    set(TOTD_PLATFORM_LIBS Threads::Threads m)
    if(TOTD_SDL2)
        set(TOTD_BACKEND "SDL2 (window, OpenGL, sound)")
        list(APPEND TOTD_SOURCES src/plat_sdl2.c)
        if(TARGET SDL2::SDL2)
            list(APPEND TOTD_PLATFORM_LIBS SDL2::SDL2)
        else()
            list(APPEND TOTD_PLATFORM_LIBS ${SDL2_LIBRARIES})
        endif()
    else()
        set(TOTD_BACKEND "headless (no window, no sound device)")
        list(APPEND TOTD_SOURCES src/plat_headless.c)
    endif()
endif()

add_executable(totd ${TOTD_SOURCES})
target_include_directories(totd PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${DCRECOMP_INCLUDE_DIR}
)
if(NOT WIN32 AND TOTD_SDL2 AND NOT TARGET SDL2::SDL2)
    target_include_directories(totd PRIVATE ${SDL2_INCLUDE_DIRS})
endif()
if(WIN32)
    target_link_libraries(totd dcrecomp_core ${GAME_LIBS} ${TOTD_PLATFORM_LIBS})
else()
    # The batches of game code call into each other and into the runtime, and
    # the runtime calls back: GNU ld reads each archive once unless told to
    # go round again. -rdynamic puts the recompiled functions' names in crash
    # backtraces.
    target_link_libraries(totd -Wl,--start-group dcrecomp_core ${GAME_LIBS} -Wl,--end-group ${TOTD_PLATFORM_LIBS})
    target_link_options(totd PRIVATE -rdynamic)
endif()

# Large stack for deep recompiled call chains. Elsewhere the platform layer
# runs the game on a stack it allocates itself (plat_run_main in plat_posix.c).
if(MSVC)
    target_link_options(totd PRIVATE /STACK:536870912)  # 512MB: the scene graph traversal recurses deeply
elseif(WIN32)
    target_link_options(totd PRIVATE -Wl,--stack,536870912)
endif()

if(WIN32)
    # SDL2main needed for WinMain entry point
    find_package(SDL2 QUIET CONFIG)
    if(SDL2_FOUND AND TARGET SDL2::SDL2main)
        target_link_libraries(totd SDL2::SDL2main)
    endif()
endif()

# ========== Install ==========
install(TARGETS totd RUNTIME DESTINATION bin)

# Print summary
message(STATUS "")
message(STATUS "=== Typing of the Dead Static Recompilation ===")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "Game code files: ${GAME_SOURCE_COUNT}")
message(STATUS "Platform layer: ${TOTD_BACKEND}")
message(STATUS "")
