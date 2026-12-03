#!/usr/bin/env bash
# One-time local setup. Everything is installed for the current user only (no sudo):
#   ./.venv          cmake, ninja, clang-format, clang-tidy, gcovr, pre-commit (via uv)
#   $VCPKG_ROOT      vcpkg (default ~/.local/share/vcpkg, shared by your C++ projects)
#   build/<preset>/vcpkg_installed   this project's C++ dependencies (vcpkg manifest mode)
# Requires: git, uv (https://docs.astral.sh/uv/), a C++ compiler (g++ or clang++).
set -euo pipefail
cd "$(dirname "$0")/.."

command -v uv >/dev/null || { echo "uv not found: curl -LsSf https://astral.sh/uv/install.sh | sh"; exit 1; }

# ---------- developer tools into ./.venv
uv venv --quiet --allow-existing --python 3.12 .venv
uv pip install --quiet --python .venv/bin/python -r requirements-dev.txt

# ---------- vcpkg (user-local)
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/.local/share/vcpkg}"
if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
  git clone --quiet https://github.com/microsoft/vcpkg.git "$VCPKG_ROOT"
  "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
fi
# Pin the dependency versions to the current vcpkg commit (only the first time)
grep -q builtin-baseline vcpkg.json || "$VCPKG_ROOT/vcpkg" x-update-baseline --add-initial-baseline

# Make `source .venv/bin/activate` also set VCPKG_ROOT
grep -q VCPKG_ROOT .venv/bin/activate || echo "export VCPKG_ROOT=\"$VCPKG_ROOT\"" >> .venv/bin/activate
# shellcheck disable=SC1091
source .venv/bin/activate

# ---------- first configure: downloads and builds gtest/benchmark into build/dev
cmake --preset dev

# ---------- git hooks (pre-commit + pre-push) and a first formatting pass
[ -d .git ] || git init -q -b main
pre-commit install
pre-commit run --all-files >/dev/null || true   # applies formatters; re-run to see remaining issues

echo
echo "Done. Activate with:  source .venv/bin/activate"
echo "Build and test:       cmake --build --preset dev && ctest --preset dev"
