#!/usr/bin/env bash
# Checks a version published on PyPI the way a user gets it:
#
#   packaging/verify-pypi-release.sh VERSION MOCK_SERVER
#
# Installs exactly tokstress==VERSION from pypi.org with pip in a fresh venv, retrying for up to 10
# minutes (the index can lag behind an upload), then checks that `tokstress --version` prints VERSION
# and runs it against MOCK_SERVER, a tokstress_mock_server for this system (smoke-test-binary.sh).
# A failure names the step: install from PyPI, version check or smoke test.
set -euo pipefail

version=${1:?usage: $0 VERSION MOCK_SERVER}
mock=${2:?usage: $0 VERSION MOCK_SERVER}
timeout=${VERIFY_TIMEOUT:-600}    # seconds; shorter only in tests
interval=${VERIFY_INTERVAL:-30}

work=$(mktemp -d)
step="set up a venv"
reason="see the output above"
finish() {
    local status=$?
    rm -rf "$work"
    [[ $status -eq 0 ]] && return
    local message
    message="tokstress $version from PyPI on $(uname -sm): step '$step' failed: $reason"
    echo "FAILED: $message" >&2
    if [[ -n "${GITHUB_ACTIONS:-}" ]]; then
        echo "::error title=PyPI release check failed::$message"
    fi
}
trap finish EXIT

python3 -m venv "$work/venv"

step="install from PyPI"
# --isolated: no pip configuration or PIP_* variables, so nothing but pypi.org is asked.
# --no-cache-dir: pip would otherwise reuse the index page from before the upload.
install=("$work/venv/bin/python" -m pip --isolated --disable-pip-version-check install
    --no-cache-dir --index-url https://pypi.org/simple/ --only-binary ":all:" "tokstress==$version")
attempt=1
until "${install[@]}" > "$work/pip.log" 2>&1; do
    echo "attempt $attempt, after ${SECONDS}s: tokstress $version is not installable yet:" \
        "$(grep -E '^ERROR' "$work/pip.log" | tail -n 1 || true)"
    if ((SECONDS + interval > timeout)); then
        cat "$work/pip.log" >&2
        reason="still not installable after $attempt attempts in ${SECONDS}s"
        exit 1
    fi
    sleep "$interval"
    attempt=$((attempt + 1))
done
echo "attempt $attempt, after ${SECONDS}s: installed tokstress $version"
exe="$work/venv/bin/tokstress"

step="version check"
printed=$("$exe" --version)
if [[ "$printed" != "tokstress $version" ]]; then
    reason="--version prints '$printed', expected 'tokstress $version'"
    exit 1
fi

step="smoke test"
"$(dirname "$0")/smoke-test-binary.sh" "$exe" "$mock"

echo "tokstress $version from PyPI works on $(uname -sm)"
