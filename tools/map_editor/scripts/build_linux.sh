#!/bin/bash

# Build folder
BUILD_DIR="build"

# Go to the project root (three levels above the scripts folder)
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
cd "$PROJECT_ROOT"

echo "========================================"
echo "  Map Editor - Build Script (Linux)"
echo "========================================"
echo "Project root: $PROJECT_ROOT"
echo

# Create it if missing
if [ ! -d "$BUILD_DIR" ]; then
    mkdir $BUILD_DIR
fi

# Generate the build files with CMake, clang-17 and libc++
cmake -S . -B $BUILD_DIR -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -G Ninja \
    -DCMAKE_C_COMPILER=clang-17 \
    -DCMAKE_CXX_COMPILER=clang++-17 \
    -DCMAKE_CXX_FLAGS="-stdlib=libc++"

if [ $? -ne 0 ]; then
    echo
    echo "ERROR: CMake configuration failed!"
    exit 1
fi

# Build the project (map_editor only)
cmake --build $BUILD_DIR --target map_editor

if [ $? -ne 0 ]; then
    echo
    echo "ERROR: Build failed!"
    exit 1
fi

echo
echo "========================================"
echo "  Build completed successfully!"
echo "========================================"
echo
echo "Executable: $BUILD_DIR/tools/map_editor/map_editor"
echo

# Run the binary
./$BUILD_DIR/tools/map_editor/map_editor
