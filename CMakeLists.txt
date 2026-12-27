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
    add_compile_options(-Wall -Wextra -O2 -ffast-math)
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
add_executable(totd src/main.c src/gfx_win32.c src/audio_win32.c src/sh4_verify.c src/wordpack.c)
target_include_directories(totd PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${DCRECOMP_INCLUDE_DIR}
)
target_link_libraries(totd dcrecomp_core ${GAME_LIBS} opengl32 gdi32 user32 winmm)

# Large stack for deep recompiled call chains
if(MSVC)
    target_link_options(totd PRIVATE /STACK:536870912)  # 512MB: the scene graph traversal recurses deeply
else()
    target_link_options(totd PRIVATE -Wl,-z,stacksize=67108864)
endif()

# SDL2main needed for WinMain entry point
find_package(SDL2 QUIET CONFIG)
if(SDL2_FOUND AND TARGET SDL2::SDL2main)
    target_link_libraries(totd SDL2::SDL2main)
endif()

# Math library on Unix
if(UNIX)
    target_link_libraries(totd m)
endif()

# ========== Install ==========
install(TARGETS totd RUNTIME DESTINATION bin)

# Print summary
message(STATUS "")
message(STATUS "=== Typing of the Dead Static Recompilation ===")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "Game code files: ${GAME_SOURCE_COUNT}")
message(STATUS "")
