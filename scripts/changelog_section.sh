#!/usr/bin/env bash
# Prints the section of one version in a changelog (Keep a Changelog format), without its heading
# and surrounding blank lines, for the release notes on GitHub and GitLab:
#
#   scripts/changelog_section.sh VERSION [FILE]     # 0.3.1, no "v"; FILE: CHANGELOG.md, - is stdin
#
# Fails if the section is missing or empty.
set -euo pipefail

if [[ $# -lt 1 || $# -gt 2 || -z "$1" ]]; then
    echo "usage: $0 VERSION [FILE]" >&2
    exit 2
fi
version=$1
file=${2:-"$(dirname "$0")/../CHANGELOG.md"}

# $(...) drops the trailing blank lines, awk the leading ones.
section=$(awk -v heading="## [$version]" '
    index($0, heading) == 1 { found = 1; next }
    found && /^## / { found = 0 }
    found && (started || NF) { started = 1; print }
' "$file")
if [[ -z "$section" ]]; then
    echo "no section [$version], or an empty one, in $file" >&2
    exit 1
fi
printf '%s\n' "$section"
