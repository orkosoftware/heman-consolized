# The iOS app, built on a Mac (or GitHub's, see .github/workflows/ios.yml). It uses our own ARM processor (src/arm_core.h):
# iOS does not let an app make code while it runs, which dynarmic needs.
cmake_minimum_required(VERSION 3.24)
project(heman_ios VERSION 0.9.5 LANGUAGES C CXX OBJC OBJCXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(PORT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(EXT ${PORT}/external)
set(HEMAN_BUILD 1 CACHE STRING "build number")
set(SDL_SHARED OFF CACHE BOOL "")
set(SDL_STATIC ON CACHE BOOL "")
set(SDL_TESTS OFF CACHE BOOL "")
set(SDL_CAMERA OFF CACHE BOOL "")
set(SDL_GPU OFF CACHE BOOL "")
add_subdirectory(${EXT}/SDL ${CMAKE_CURRENT_BINARY_DIR}/SDL EXCLUDE_FROM_ALL)
file(GLOB SRC ${PORT}/src/*.cpp)
list(FILTER SRC EXCLUDE REGEX "android_setup|xp_compat|cpu_native|/cpu\\.cpp")
add_executable(heman MACOSX_BUNDLE ${SRC} setup_ios.mm)
configure_file(${PORT}/src/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/version.h @ONLY)
target_include_directories(heman PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated ${PORT}/src ${EXT}/stb)
target_compile_definitions(heman PRIVATE HEMAN_ARM_CORE HEMAN_RELEASE GLES_SILENCE_DEPRECATION)
target_compile_options(heman PRIVATE -fsigned-char -Wno-deprecated-declarations -fno-char8_t)
target_link_libraries(heman PRIVATE SDL3::SDL3-static z "-framework AudioToolbox" "-framework UIKit" "-framework QuartzCore"
    "-framework UniformTypeIdentifiers" "-framework OpenGLES")
set_target_properties(heman PROPERTIES
    OUTPUT_NAME HeManConsolized
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER com.orkosoftware.hemanconsolized
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
    XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES  # setup_ios.mm needs it; Xcode projects ignore per-language flags
    XCODE_ATTRIBUTE_ENABLE_BITCODE NO)
