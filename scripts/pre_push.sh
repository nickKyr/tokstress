#!/usr/bin/env bash
# Pre-push hook: build and run the fast tests with the project's own toolchain (.venv),
# so it works even if the venv is not activated in the shell that runs `git push`.
set -euo pipefail
cd "$(dirname "$0")/.."
# shellcheck disable=SC1091
[ -f .venv/bin/activate ] && source .venv/bin/activate
cmake --preset dev >/dev/null
cmake --build --preset dev
ctest --preset dev -LE slow   # CI runs the slow ones too
