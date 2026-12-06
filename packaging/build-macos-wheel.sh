#!/usr/bin/env bash
# Builds the macOS arm64 wheel into dist/ and checks that it installs and runs:
#
#   ./packaging/build-macos-wheel.sh
#
# Needs: the Xcode command line tools, uv (`brew install uv`) and VCPKG_ROOT set to a vcpkg checkout.
# The first build compiles vcpkg's dependencies for the wheel's minimum macOS (cached afterwards).
set -euo pipefail
cd "$(dirname "$0")/.."

: "${VCPKG_ROOT:?set VCPKG_ROOT to your vcpkg checkout}"
[[ "$(uname -sm)" == "Darwin arm64" ]] || { echo "needs macOS on arm64" >&2; exit 1; }

# Keep in step with VCPKG_OSX_DEPLOYMENT_TARGET in packaging/vcpkg-triplets/arm64-osx-wheel.cmake.
export MACOSX_DEPLOYMENT_TARGET=11.0

rm -rf dist/raw
rm -f dist/tokstress-*-macosx_*.whl
uv build --wheel --out-dir dist/raw .

# The dependencies are linked statically, so delocate should find nothing to bundle; it fails if
# the executable needs a library outside macOS or is not arm64.
cp dist/raw/tokstress-*.whl dist/
rm -rf dist/raw
wheel=$(ls dist/tokstress-*-py3-none-macosx_*_arm64.whl)
uvx --from delocate delocate-listdeps --all "$wheel"
uvx --from delocate delocate-wheel --require-archs arm64 -v "$wheel"

# Smoke test in a throwaway environment: the script must be the executable itself.
venv=$(mktemp -d)
trap 'rm -rf "$venv"' EXIT
uv venv --quiet "$venv"
uv pip install --quiet --python "$venv/bin/python" "$wheel"
file "$venv/bin/tokstress" | grep -q "Mach-O 64-bit executable arm64"
"$venv/bin/tokstress" --version
echo "built $wheel"
