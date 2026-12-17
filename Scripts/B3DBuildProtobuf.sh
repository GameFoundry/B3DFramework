#!/bin/sh

. ./B3DBuildCommon.sh

echo "Builds Protocol Buffers (protobuf) from source"
echo ""

# Check prerequisites
if ! command -v cmake &> /dev/null; then
    echo "[Error] CMake is not installed. Please install CMake 4.2 or later."
    exit 1
fi

PROTOBUF_VERSION="v21.12"
PROTOBUF_REVISION="f0dc78d7e6e331b8c6bb2d5283e06aa26883ca7c"
ProtobufSource="$CurrentDirectory/../Intermediate/DependencySources/protobuf-$PROTOBUF_VERSION"
ProtobufOutputFolder="$PlatformDependencyFolder/Protobuf"

B3DCheckoutDependency "$ProtobufSource" "${B3D_PROTOBUF_SOURCE:-https://github.com/protocolbuffers/protobuf.git}" \
	"$PROTOBUF_VERSION" "$PROTOBUF_REVISION" || exit 1

cd "$ProtobufSource" || exit 1

# Cross builds need a target runtime and a matching protoc that runs on the build machine.
if [ -n "$ProtobufPlatformSource" ]; then
	HostProtoc="$CurrentDirectory/../Dependencies/Protobuf/bin/Release/protoc.exe"

	if [ ! -x "$HostProtoc" ] || [ "$("$HostProtoc" --version | tr -d '\r')" != "libprotoc 3.21.12" ]; then
		cmake -S . -B build-host -G "Visual Studio 18 2026" -A x64 \
			-Dprotobuf_BUILD_TESTS=OFF -Dprotobuf_WITH_ZLIB=OFF || exit 1

		cmake --build build-host --config Release --target protoc || exit 1
		HostProtoc="$ProtobufSource/build-host/Release/protoc.exe"
	fi

	cmake -S "$ProtobufPlatformSource" -B "$DependencyBuildFolder" -G "$CMakeGenerator" \
		-DPROTOBUF_SOURCE="$ProtobufSource" -DCMAKE_INSTALL_PREFIX="$ProtobufOutputFolder" \
		-Dprotobuf_BUILD_TESTS=OFF -Dprotobuf_BUILD_SHARED_LIBS=OFF $B3D_EXTRA_CMAKE_ARGS || exit 1

	cmake --build "$DependencyBuildFolder" --config Release --target libprotobuf-lite || exit 1

	B3DCleanDependencyFolder "$ProtobufOutputFolder" || exit 1
	cmake --install "$DependencyBuildFolder" --config Release || exit 1

	mkdir -p "$ProtobufOutputFolder/bin/Release" || exit 1
	cp -p "$HostProtoc" "$ProtobufOutputFolder/bin/Release/protoc.exe" || exit 1

	B3DStampDependencyBuild "$ProtobufOutputFolder"
	exit $?
fi

# Setup Protobuf output folders
echo "Output folder: $ProtobufOutputFolder"

B3DCleanDependencyFolder "$ProtobufOutputFolder"
mkdir -p "$ProtobufOutputFolder/include/"
mkdir -p "$ProtobufOutputFolder/lib/"
mkdir -p "$ProtobufOutputFolder/bin/"

if [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
    mkdir -p "$ProtobufOutputFolder/lib/Release/"
    mkdir -p "$ProtobufOutputFolder/lib/Debug/"
    mkdir -p "$ProtobufOutputFolder/bin/Release/"
    mkdir -p "$ProtobufOutputFolder/bin/Debug/"
fi

# Create build directory
mkdir -p cmake_build
cd cmake_build

# Configure CMake
# Protobuf options:
# - protobuf_BUILD_TESTS=OFF: Don't build tests
# - protobuf_BUILD_SHARED_LIBS=OFF: Build static libraries
# - protobuf_MSVC_STATIC_RUNTIME=OFF: Use dynamic MSVC runtime (default)
echo "Configuring CMake..."

cmake .. -G "$CMakeGenerator" \
    -DCMAKE_INSTALL_PREFIX="install" \
    -Dprotobuf_BUILD_TESTS=OFF \
    -Dprotobuf_BUILD_SHARED_LIBS=OFF \
    -Dprotobuf_MSVC_STATIC_RUNTIME=OFF || exit 1

# Build based on platform
if [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
    echo "Building Release configuration..."
    cmake --build . --config Release || exit 1

    echo "Building Debug configuration..."
    cmake --build . --config Debug || exit 1

    # Install to temporary location
    echo "Installing Release build..."
    cmake --install . --config Release || exit 1

    echo "Installing Debug build..."
    cmake --install . --config Debug || exit 1

    # Copy Release binaries
    echo "Copying Release binaries..."
    cp -p install/bin/protoc.exe "$ProtobufOutputFolder/bin/Release/" 2>/dev/null || true
    cp -p install/lib/*.lib "$ProtobufOutputFolder/lib/Release/" 2>/dev/null || true

    # Copy Debug binaries
    # Note: Debug protoc.exe is typically in Debug/ subdirectory
    echo "Copying Debug binaries..."
    cp -p Debug/protoc.exe "$ProtobufOutputFolder/bin/Debug/" 2>/dev/null || true
    cp -p Debug/*.lib "$ProtobufOutputFolder/lib/Debug/" 2>/dev/null || true
    cp -p Debug/*.pdb "$ProtobufOutputFolder/bin/Debug/" 2>/dev/null || true

    # Copy includes
    echo "Copying headers..."
    cp -a install/include/google "$ProtobufOutputFolder/include/" 2>/dev/null || true

else
    echo "Building Release configuration..."
    cmake --build . --config Release || exit 1

    # Install to temporary location
    echo "Installing Release build..."
    cmake --install . --config Release || exit 1

    # Copy Release binaries
    echo "Copying Release binaries..."
    cp -p install/bin/protoc "$ProtobufOutputFolder/bin/" 2>/dev/null || true
    cp -p install/lib/${StaticLibraryPrefix}protobuf${StaticLibraryExtension} "$ProtobufOutputFolder/lib/" 2>/dev/null || true
    cp -p install/lib/${StaticLibraryPrefix}protoc${StaticLibraryExtension} "$ProtobufOutputFolder/lib/" 2>/dev/null || true

    # Copy includes
    echo "Copying headers..."
    cp -a install/include/google "$ProtobufOutputFolder/include/" 2>/dev/null || true
fi

B3DStampDependencyBuild "$ProtobufOutputFolder"

echo ""
echo "======================================================================"
echo "Build complete!"
echo "======================================================================"
echo ""
echo "Protocol Buffers has been built and installed to:"
echo "  $ProtobufOutputFolder"
echo ""
echo "Important: Make sure to add the protoc compiler to your PATH:"
if [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
    echo "  set PATH=%PATH%;$ProtobufOutputFolder\\bin\\Release"
else
    echo "  export PATH=\$PATH:$ProtobufOutputFolder/bin"
fi
echo ""
echo "The protoc compiler is required by GameNetworkingSockets during the"
echo "CMake configuration step."
echo ""
