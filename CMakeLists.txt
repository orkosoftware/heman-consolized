cmake_minimum_required(VERSION 3.20)
project(heman_port VERSION 0.9.5 LANGUAGES C CXX RC)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(EXT ${CMAKE_CURRENT_SOURCE_DIR}/external)

# ---- zlib (static, sources only)
file(GLOB ZLIB_SRC ${EXT}/zlib/*.c)
list(FILTER ZLIB_SRC EXCLUDE REGEX "gz.*\\.c$")
add_library(zlib_static STATIC ${ZLIB_SRC})
target_include_directories(zlib_static PUBLIC ${EXT}/zlib)

# The game runs on src/arm_core.h, which makes no program code while it runs. OFF uses dynarmic instead (64-bit only), to compare.
option(HEMAN_ARM_CORE "run the game on our own ARM processor instead of dynarmic" ON)
if(CMAKE_SIZEOF_VOID_P EQUAL 4)  # -DCMAKE_TOOLCHAIN_FILE=tools/i686.cmake
    set(HEMAN_XP_DEFAULT ON)
else()
    set(HEMAN_XP_DEFAULT OFF)
endif()

# The 32-bit program also runs on Windows XP: src/xp_compat.cpp supplies what XP lacks, and XP's own C runtime is used.
option(HEMAN_XP "32-bit Windows: run on Windows XP too" ${HEMAN_XP_DEFAULT})

# ---- dynarmic (only with HEMAN_ARM_CORE off; built separately, see tools/build.sh)
set(DYNARMIC_BUILD ${CMAKE_CURRENT_SOURCE_DIR}/build-dynarmic CACHE PATH "dynarmic build dir")
add_library(dynarmic_libs INTERFACE)
if(NOT HEMAN_ARM_CORE)
target_include_directories(dynarmic_libs INTERFACE
    ${EXT}/dynarmic/src ${EXT}/dynarmic/externals/mcl/include ${EXT}/dynarmic/externals/fmt/include
    ${EXT}/boost_1_86_0)
target_link_libraries(dynarmic_libs INTERFACE
    ${DYNARMIC_BUILD}/src/dynarmic/libdynarmic.a
    ${DYNARMIC_BUILD}/externals/mcl/src/libmcl.a
    ${DYNARMIC_BUILD}/externals/fmt/libfmt.a
    ${DYNARMIC_BUILD}/externals/zydis/libZydis.a
    ${DYNARMIC_BUILD}/externals/zydis/zycore/libZycore.a)
endif()

# ---- SDL3
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    if(HEMAN_XP)
        set(SDL3_FOLDER ${CMAKE_CURRENT_SOURCE_DIR}/sdk/SDL3-xp)  # static
    else()
        set(SDL3_FOLDER ${CMAKE_CURRENT_SOURCE_DIR}/sdk/SDL3-x86)
    endif()
else()
    set(SDL3_FOLDER ${CMAKE_CURRENT_SOURCE_DIR}/sdk/SDL3)
endif()
set(SDL3_DIR ${SDL3_FOLDER}/lib/cmake/SDL3)
find_package(SDL3 REQUIRED CONFIG)

add_executable(heman WIN32
    src/main.cpp src/mem.cpp src/cpu.cpp src/cpu_core.cpp src/xp_compat.cpp src/elf.cpp
    src/hle_libc.cpp src/hle_stdio.cpp src/hle_pthread.cpp src/hle_android.cpp
    src/hle_jni.cpp src/hle_gl.cpp src/hle_sles.cpp src/gamepad.cpp src/menu.cpp src/texpatch.cpp src/button_art.cpp src/setup.cpp src/setup_ui.cpp src/controls.cpp src/title_music.cpp
    src/heman.rc)
set_target_properties(heman PROPERTIES OUTPUT_NAME heman-consolized)
target_include_directories(heman PRIVATE ${EXT}/stb)
if(HEMAN_ARM_CORE)
    target_compile_definitions(heman PRIVATE HEMAN_ARM_CORE)
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_compile_options(heman PRIVATE -msse2 -mfpmath=sse)
    target_link_options(heman PRIVATE -Wl,--large-address-aware)
endif()
if(HEMAN_XP)
    target_compile_definitions(heman PRIVATE HEMAN_XP)
    target_link_options(heman PRIVATE -Wl,--major-os-version=5 -Wl,--minor-os-version=1
        -Wl,--major-subsystem-version=5 -Wl,--minor-subsystem-version=1)
endif()
configure_file(src/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/version.h @ONLY)
target_include_directories(heman PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
# Release builds (tools/release/make_release.py): no development fall-backs, an icon, no build paths in the program.
option(HEMAN_RELEASE "build for a public release" OFF)
set(HEMAN_ICON "" CACHE FILEPATH "icon (.ico) to put in the program")
if(HEMAN_RELEASE)
    target_compile_definitions(heman PRIVATE HEMAN_RELEASE)
    target_compile_options(heman PRIVATE -ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=heman -ffile-prefix-map=${EXT}=ext)
    target_link_options(heman PRIVATE -Wl,--no-insert-timestamp)
endif()
if(HEMAN_ICON)
    configure_file(${HEMAN_ICON} ${CMAKE_CURRENT_BINARY_DIR}/generated/heman.ico COPYONLY)
    set_property(SOURCE src/heman.rc APPEND PROPERTY COMPILE_DEFINITIONS HEMAN_ICON)
endif()
target_compile_options(heman PRIVATE
    -Wno-deprecated-declarations -fno-char8_t)
target_link_libraries(heman PRIVATE dynarmic_libs zlib_static SDL3::SDL3 $<$<PLATFORM_ID:Windows>:mfuuid> $<$<PLATFORM_ID:Windows>:ole32> $<$<PLATFORM_ID:Windows>:gdiplus> $<$<BOOL:${HEMAN_XP}>:-lmsvcrt-os> -static-libgcc -static-libstdc++)

# Copy the game executable and SDL into the game folder so it can be launched by double-clicking.
option(HEMAN_COPY_TO_GAMEROOT "copy the built exe into gameroot" ON)
set(GAME_DIR ${CMAKE_CURRENT_SOURCE_DIR}/gameroot)
if(HEMAN_COPY_TO_GAMEROOT)
add_custom_command(TARGET heman POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:heman> ${GAME_DIR}/heman-consolized.exe
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SDL3_FOLDER}/bin/SDL3.dll ${GAME_DIR}/SDL3.dll)
endif()
