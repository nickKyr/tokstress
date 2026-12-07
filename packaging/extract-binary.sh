#!/usr/bin/env bash
# Extracts the tokstress executable from a wheel as a standalone binary for the GitHub release:
#
#   packaging/extract-binary.sh OUTPUT WHEEL
#
# Fails unless exactly one wheel is given (pass the glob: a second match is an error), the wheel
# bundles no shared libraries (auditwheel's <name>.libs/, delocate's .dylibs/: the binary alone
# could not find them), it holds exactly one *.data/scripts/tokstress, and that executable links
# only system libraries: glibc on Linux (ldd), libSystem and libc++ on macOS (otool -L). Writes
# OUTPUT, executable, and OUTPUT.sha256 in the format `sha256sum -c` and `shasum -a 256 -c` check.
set -euo pipefail

out=$1
shift
if [[ $# -ne 1 ]]; then
    echo "expected exactly one wheel, got $#: $*" >&2
    exit 1
fi
wheel=$1
[[ -f "$wheel" ]] || { echo "no wheel: $wheel" >&2; exit 1; }  # an unmatched glob stays literal

members=$(unzip -Z1 "$wheel")
if grep -E '(^|/)[^/]*\.(libs|dylibs)/' <<< "$members"; then
    echo "$wheel bundles the shared libraries above: the binary alone would not run" >&2
    exit 1
fi
binary=$(grep -E '^[^/]+\.data/scripts/tokstress$' <<< "$members" || true)
count=$(grep -c . <<< "$binary" || true)
if [[ $count -ne 1 ]]; then
    echo "expected exactly one *.data/scripts/tokstress in $wheel, found $count" >&2
    exit 1
fi

mkdir -p "$(dirname "$out")"
unzip -p "$wheel" "$binary" > "$out"
chmod +x "$out"

case "$(uname -s)" in
    Linux)
        ldd "$out"
        if ldd "$out" | grep -E 'libstdc\+\+|libgcc_s|libssl|libcrypto'; then
            echo "$out links the libraries above, which should be static" >&2
            exit 1
        fi
        sha256=(sha256sum)
        ;;
    Darwin)
        otool -L "$out"
        unexpected=$(otool -L "$out" | tail -n +2 | awk '{print $1}' |
            grep -vxE '/usr/lib/libSystem\.B\.dylib|/usr/lib/libc\+\+\.1\.dylib' || true)
        if [[ -n "$unexpected" ]]; then
            echo "$out links libraries other than libSystem and libc++:" \
                "$(tr '\n' ' ' <<< "$unexpected")" >&2
            exit 1
        fi
        sha256=(shasum -a 256)
        ;;
    *)
        echo "unsupported system: $(uname -s)" >&2
        exit 1
        ;;
esac

"$out" --version
(cd "$(dirname "$out")" && "${sha256[@]}" "$(basename "$out")" > "$(basename "$out").sha256")
cat "$out.sha256"
