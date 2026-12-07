#!/usr/bin/env bash
# Installs a wheel the way a user would and runs it:
#
#   packaging/smoke-test-wheel.sh WHEEL MOCK_SERVER
#
# Checks, in a fresh venv: `tokstress` on PATH is the native executable itself (no Python shim),
# `tokstress --version` matches the wheel's version, and a 5-second run against the mock server
# succeeds without errors (smoke-test-binary.sh). MOCK_SERVER is a tokstress_mock_server binary
# from the same build.
set -euo pipefail

wheel=$1
mock=$2
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

python3 -m venv "$work/venv"
"$work/venv/bin/pip" install --quiet "$wheel"
exe="$work/venv/bin/tokstress"

python3 - "$exe" <<'EOF'
import sys
magic = open(sys.argv[1], "rb").read(4)
assert magic in (b"\x7fELF", b"\xcf\xfa\xed\xfe"), f"not a native executable: {magic!r}"
EOF

version=$(basename "$wheel" | cut -d- -f2)
"$exe" --version
[[ "$("$exe" --version)" == "tokstress $version" ]] || { echo "version is not $version" >&2; exit 1; }

"$(dirname "$0")/smoke-test-binary.sh" "$exe" "$mock"
