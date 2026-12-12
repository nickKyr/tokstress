#!/usr/bin/env bash
# Mirrors a release from GitHub to GitLab: pushes `main` and the tag, then creates the GitLab
# release, or updates it if it exists. Run by the `mirror-gitlab` job in release.yml:
#
#   packaging/mirror-to-gitlab.sh TAG
#
# Needs a clone with origin/main and the tag, jq, gh (GH_TOKEN), GITHUB_REPOSITORY (owner/name), and
# GITLAB_TOKEN: a GitLab project access token (Maintainer; api, write_repository). The token stays in
# the environment and in pipes: never in a URL, a command line or a file.
#
# Never forces a push. Everything that can be checked is checked before anything is changed.
set -euo pipefail

tag=${1:?usage: $0 TAG}
: "${GITLAB_TOKEN:?}" "${GITHUB_REPOSITORY:?}"
gitlab=${GITLAB_URL:-https://gitlab.com}   # another server only in tests
project=${GITLAB_PROJECT:-NikolausK/tokstress}
remote="$gitlab/$project.git"
api="$gitlab/api/v4/projects/${project//\//%2F}"

die() {
    echo "error: $*" >&2
    exit 1
}

[[ "$tag" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "not a release tag (vX.Y.Z): $tag"
version=${tag#v}
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# git with the token from the environment, through a credential helper that only names the variable.
gitlab_git() {
    # shellcheck disable=SC2016  # expanded by the helper's shell, not here
    GIT_TERMINAL_PROMPT=0 git -c credential.helper= \
        -c credential.helper='!f() { echo username=oauth2; echo "password=$GITLAB_TOKEN"; }; f' "$@"
}

# request METHOD PATH [JSON_FILE]: calls the API, writes the body to $tmp/response and sets $status.
request() {
    local args=(--silent --show-error --max-time 60 --request "$1" --output "$tmp/response"
        --write-out '%{http_code}')
    if [[ $# -eq 3 ]]; then
        args+=(--header 'Content-Type: application/json' --data-binary "@$3")
    fi
    # The token header comes from stdin, so that it is not in curl's command line.
    status=$(printf 'header = "PRIVATE-TOKEN: %s"\n' "$GITLAB_TOKEN" |
        curl --config - "${args[@]}" "$api$2") || die "$1 $2: cannot reach $gitlab"
}

# The same, and fails unless the answer is 2xx.
require() {
    request "$@"
    [[ "$status" == 2* ]] || die "$1 $2: HTTP $status: $(head -c 500 "$tmp/response")"
}

# --- checks, without changing anything
tag_object=$(git rev-parse --verify --quiet "refs/tags/$tag") || die "no tag $tag in this clone"
git rev-parse --verify --quiet refs/remotes/origin/main > /dev/null || die "no origin/main"

# The notes as of the tag, like the GitHub release's.
git show "$tag:CHANGELOG.md" > "$tmp/changelog"
"$here/../scripts/changelog_section.sh" "$version" "$tmp/changelog" > "$tmp/notes"

gh release view "$tag" --repo "$GITHUB_REPOSITORY" --json url,assets > "$tmp/github" ||
    die "no GitHub release $tag: its files are what the GitLab release links to"
printf '\nGitHub release: %s\n' "$(jq -r .url "$tmp/github")" >> "$tmp/notes"

# [{name, url, link_type}] for the standalone binaries and their checksums.
jq '[.assets[] | select(.name | startswith("tokstress-linux-") or startswith("tokstress-macos-"))
    | {name, url, link_type: (if .name | endswith(".sha256") then "other" else "package" end)}]' \
    "$tmp/github" > "$tmp/links"
for name in tokstress-linux-x86_64 tokstress-macos-arm64; do
    for file in "$name" "$name.sha256"; do
        jq -e --arg name "$file" 'any(.[]; .name == $name)' "$tmp/links" > /dev/null ||
            die "the GitHub release $tag has no $file"
    done
done

remote_tag=$(gitlab_git ls-remote "$remote" "refs/tags/$tag" | cut -f 1)
if [[ -n "$remote_tag" && "$remote_tag" != "$tag_object" ]]; then
    die "GitLab has a different $tag ($remote_tag, here $tag_object). If it was moved on purpose," \
        "replace it by hand, then run this again: git push --force $remote refs/tags/$tag"
fi

# --- main and the tag
gitlab_git push "$remote" refs/remotes/origin/main:refs/heads/main
gitlab_git push "$remote" "refs/tags/$tag:refs/tags/$tag"

# --- the release
jq -n --arg tag "$tag" --arg name "tokstress $version" --rawfile description "$tmp/notes" \
    --slurpfile links "$tmp/links" \
    '{tag_name: $tag, name: $name, description: $description, assets: {links: $links[0]}}' \
    > "$tmp/release"
request GET "/releases/$tag"
case "$status" in
    404)
        require POST /releases "$tmp/release"
        echo "created $gitlab/$project/-/releases/$tag"
        ;;
    200)
        jq '{name, description}' "$tmp/release" > "$tmp/update"
        require PUT "/releases/$tag" "$tmp/update"
        # Updating a release does not touch its links: update those with the same name, add the rest.
        require GET "/releases/$tag/assets/links?per_page=100"
        cp "$tmp/response" "$tmp/existing"
        jq -c '.[]' "$tmp/links" > "$tmp/each"
        while IFS= read -r link; do
            printf '%s' "$link" > "$tmp/link"
            id=$(jq -r --slurpfile link "$tmp/link" \
                'first(.[] | select(.name == $link[0].name) | .id) // empty' "$tmp/existing")
            if [[ -n "$id" ]]; then
                require PUT "/releases/$tag/assets/links/$id" "$tmp/link"
            else
                require POST "/releases/$tag/assets/links" "$tmp/link"
            fi
        done < "$tmp/each"
        echo "updated $gitlab/$project/-/releases/$tag"
        ;;
    *) die "GET /releases/$tag: HTTP $status: $(head -c 500 "$tmp/response")" ;;
esac
