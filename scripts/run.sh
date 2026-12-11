#!/bin/bash
set -e

# Build folder
BUILD_DIR="build"

# Create it if missing
if [ ! -d "$BUILD_DIR" ]; then
    mkdir "$BUILD_DIR"
fi

# Detect the platform and pick the compiler
CMAKE_EXTRA_FLAGS=""
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"

if [[ "$(uname)" == "Darwin" ]]; then
    # macOS: system Clang (Xcode) with libc++ (the Mac default)
    echo "Detected macOS — using system Clang"
    CMAKE_EXTRA_FLAGS="-DCMAKE_BUILD_TYPE=${BUILD_TYPE}"
else
    # Linux: clang-17 with libc++ (installed by setup.sh)
    echo "Detected Linux — using clang-17 with libc++"
    CMAKE_EXTRA_FLAGS="-DCMAKE_BUILD_TYPE=${BUILD_TYPE} -DCMAKE_C_COMPILER=clang-17 -DCMAKE_CXX_COMPILER=clang++-17 -DCMAKE_CXX_FLAGS=-stdlib=libc++"
fi

# Generate the build files with CMake
cmake -S . -B "$BUILD_DIR" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -G Ninja \
    $CMAKE_EXTRA_FLAGS

# Build the project
cmake --build "$BUILD_DIR"

# Run the binary
"./$BUILD_DIR/apps/sandbox/sandbox"
