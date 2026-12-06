# arm64-osx, with a fixed minimum macOS: the default is the build machine's own
# version, and a wheel built against it would install only on that version and
# newer. Keep VCPKG_OSX_DEPLOYMENT_TARGET in step with MACOSX_DEPLOYMENT_TARGET
# in packaging/build-macos-wheel.sh.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET 11.0)
