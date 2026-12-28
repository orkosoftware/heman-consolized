#!/bin/sh
# Builds the port from source on Windows: fetches the libraries at the versions used for the
# releases, builds them, then builds heman-consolized.exe.
#
# Needs: Git for Windows (this runs in its Git Bash), LLVM-MinGW (clang on the PATH), CMake, Ninja, curl, tar.
# Usage: sh tools/build.sh [extra CMake options for heman, e.g. -DHEMAN_RELEASE=ON]
set -e
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
EXT="$ROOT/external"
mkdir -p "$EXT"

fetch() {  # fetch <dir> <url> <commit>
    if [ ! -d "$EXT/$1/.git" ]; then
        git clone --quiet "$2" "$EXT/$1"
    fi
    git -C "$EXT/$1" -c advice.detachedHead=false checkout --quiet "$3"
    git -C "$EXT/$1" submodule update --init --recursive --quiet
}

fetch dynarmic https://github.com/azahar-emu/dynarmic.git a46601580d5512d324104f985b5f0209dc980ddc
fetch SDL      https://github.com/libsdl-org/SDL.git      f00dc919ca35b9756316e86c4777392de442f9b2   # release-3.4.20
fetch zlib     https://github.com/madler/zlib.git         51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf   # v1.3.1

if [ ! -d "$EXT/boost_1_86_0/boost" ]; then  # headers only, for dynarmic
    curl -sSfL -o "$EXT/boost.tar.gz" https://archives.boost.io/release/1.86.0/source/boost_1_86_0.tar.gz
    (cd "$EXT" && tar -xzf boost.tar.gz boost_1_86_0/boost && rm boost.tar.gz)
fi

if [ ! -f "$EXT/stb/stb_image.h" ]; then
    mkdir -p "$EXT/stb"
    for f in stb_image.h stb_image_write.h; do
        curl -sSfL -o "$EXT/stb/$f" "https://raw.githubusercontent.com/nothings/stb/21866938dc8288aec83f31bb02e655a0d3847cd7/$f"
    done
fi

CC_OPTS="-G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release"

# The Windows program doesn't use dynarmic unless asked to with -DHEMAN_ARM_CORE=OFF (the Android build makes its own copy).
case " $* " in *HEMAN_ARM_CORE=OFF*) WANT_DYNARMIC=1 ;; *) WANT_DYNARMIC= ;; esac
if [ -n "$WANT_DYNARMIC" ] && [ ! -f build-dynarmic/src/dynarmic/libdynarmic.a ]; then
    cmake -S "$EXT/dynarmic" -B build-dynarmic $CC_OPTS \
        -DDYNARMIC_FRONTENDS=A32 -DDYNARMIC_TESTS=OFF -DDYNARMIC_USE_BUNDLED_EXTERNALS=ON \
        -DBoost_INCLUDE_DIR="$EXT/boost_1_86_0" \
        -DCMAKE_CXX_FLAGS="-include cstdlib -include vector -include memory -include string -include cstring -include algorithm -include functional -include optional -include array"
    cmake --build build-dynarmic
fi

if [ ! -f sdk/SDL3/bin/SDL3.dll ]; then
    cmake -S "$EXT/SDL" -B build-sdl $CC_OPTS -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF \
        -DCMAKE_INSTALL_PREFIX="$ROOT/sdk/SDL3"
    cmake --build build-sdl
    cmake --install build-sdl
fi

cmake -S . -B build $CC_OPTS "$@"
cmake --build build
cp sdk/SDL3/bin/SDL3.dll build/
echo "Built build/heman-consolized.exe"
