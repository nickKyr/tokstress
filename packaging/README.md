# Packaging: Python wheels

tokstress is published on PyPI as binary wheels, like ruff or cmake: a wheel contains only the
`tokstress` executable, which pip installs as a script, so `pip install tokstress` puts the real
executable on `PATH`. There is no Python shim and no Python API, and one wheel per platform serves
every Python version (`py3-none-<platform>`). There is no sdist.

| Platform | Wheel tag | Built by |
|---|---|---|
| Linux x86-64, glibc 2.28+ | `py3-none-manylinux_2_28_x86_64` | `wheel-linux` in `.github/workflows/release.yml`, which calls `build-linux-wheel.yml` (manylinux image, auditwheel) |
| macOS arm64, 11.0+ | `py3-none-macosx_11_0_arm64` | `wheel-macos` in `release.yml`, on GitHub's arm64 macOS runner, with `build-macos-wheel.sh` |

Both wheels go through `smoke-test-wheel.sh` before anything is published: installed in a fresh
venv, the `tokstress` on `PATH` must be the native executable, `--version` must match the wheel's
version, and a 5-second run against the mock server must succeed without errors.

The Linux wheel is also built before there is a tag: the `Release toolchain` workflow calls the same
`build-linux-wheel.yml` on pushes to `main` and pull requests that change what goes into the wheel,
and runs the extracted binary against the mock server. It uploads nothing.

Both use the same manylinux image, pinned to a dated tag in `build-linux-wheel.yml`
(`container:`), so the compiler cannot change between that check and a release. To bump it,
put a newer [dated tag](https://quay.io/repository/pypa/manylinux_2_28_x86_64?tab=tags) there, push,
and let `Release toolchain` pass before tagging. The build log starts with the image and
`gcc --version`.

`pyproject.toml` drives the build with scikit-build-core, using the same `CMakeLists.txt` as every
other build (Release; on Linux, libstdc++ and libgcc linked statically). vcpkg's dependencies are
linked statically, so the executable needs only the C library (Linux) or the system (macOS).

## Version

The version is set in one place: `project(tokstress VERSION x.y.z)` in `CMakeLists.txt`. The wheel's
version is read from there (`[tool.scikit-build.metadata.version]`), `tokstress --version` prints
it, and a test checks that the two agree. To release, change it there, add the section to
`CHANGELOG.md`, commit, and tag `vx.y.z`.

## Building a wheel locally

CI builds both wheels; to build the macOS one on a Mac (arm64):

```bash
./packaging/build-macos-wheel.sh
./packaging/smoke-test-wheel.sh dist/tokstress-*-macosx_*.whl build/wheel/tools/mock_server/tokstress_mock_server
```

The build script needs the Xcode command line tools, `uv` (`brew install uv`) and `VCPKG_ROOT`. It builds
`dist/tokstress-<version>-py3-none-macosx_11_0_arm64.whl`, checks with delocate that the executable
needs no library outside macOS, then installs the wheel in a throwaway environment and runs
`tokstress --version`. vcpkg's libraries are built for macOS 11.0 with the triplet in
`vcpkg-triplets/arm64-osx-wheel.cmake`; the first run takes a while, later ones use vcpkg's cache.

## Publishing

The `Release` workflow (`.github/workflows/release.yml`) runs on every `v*` tag:

1. `wheel-linux` + `wheel-test-linux`, `wheel-macos` (built and smoke-tested). Each also extracts
   its wheel's executable as a standalone binary with its SHA-256 (`extract-binary.sh`:
   `tokstress-linux-x86_64`, `tokstress-macos-arm64`), and `binary-test-linux` (AlmaLinux 8, glibc
   2.28) and `binary-test-macos` run them against the mock server (`smoke-test-binary.sh`). For a
   tag, `wheel-linux` also checks that the tag is `v` + the version in `CMakeLists.txt`.
2. `publish-testpypi` uploads both wheels to TestPyPI.
3. `publish-pypi` uploads them to PyPI, once you approve it (the `pypi` environment's required
   reviewer). `verify-pypi` then installs that version from PyPI on fresh Ubuntu and macOS runners,
   retrying for up to 10 minutes while the index catches up, checks `tokstress --version` and runs
   it against the mock server (`verify-pypi-release.sh`). Steps 4 and 5 do not wait for it.
4. `github-release` creates the GitHub Release with the version's `CHANGELOG.md` section, both wheels,
   and both standalone binaries with their `.sha256` files. It runs only after both binary tests
   passed, as does `publish-pypi`.
5. `mirror-gitlab` pushes `main` and the tag to <https://gitlab.com/NikolausK/tokstress> and creates
   the release there (`mirror-to-gitlab.sh`): the same changelog section, a link to the GitHub
   release, and links to its binaries and checksums. Without the secret `GITLAB_TOKEN` it does
   nothing but leave a notice.

To run only step 5 for a release that is already on GitHub: Actions > Release > Run workflow, branch
`main`, and the tag (such as `v0.3.1`) in the `tag` field. Nothing is built or uploaded, and an
existing GitLab release is updated. Pushes are never forced: if a tag was moved on GitHub after it
was mirrored, the job fails and prints the command that replaces it on GitLab.

Uploads use PyPI's trusted publishing: the job gets an OIDC token from GitHub (`id-token: write`)
and exchanges it for a short-lived upload token, so no password or API token is stored anywhere.
Started by hand (Actions > Release > Run workflow), the workflow is a rehearsal: it builds and tests
everything and uploads to TestPyPI only (files already there are skipped, since a version can be
uploaded only once).

### One-time setup

**PyPI** (<https://pypi.org>) and **TestPyPI** (<https://test.pypi.org>) are separate sites with
separate accounts; both need two-factor authentication. Add a GitHub trusted publisher on each:

- If the project does not exist there yet: account menu > **Publishing** > **Add a new pending
  publisher** > **GitHub**.
- If it exists (TestPyPI has `tokstress` from an earlier upload): the project > **Manage** >
  **Publishing** > **GitHub**. Remove publishers that are no longer used, such as a GitLab one.

| Field | PyPI | TestPyPI |
|---|---|---|
| PyPI project name (pending publisher only) | `tokstress` | `tokstress` |
| Owner | `nickKyr` | `nickKyr` |
| Repository name | `tokstress` | `tokstress` |
| Workflow name | `release.yml` | `release.yml` |
| Environment name | `pypi` | `testpypi` |

The environment must match the job's `environment:` exactly. A pending publisher does not reserve
the name: if someone else registers `tokstress` first, it is void.

**GitHub** (repository **Settings**):

1. **Environments** > **New environment** `pypi`: tick **Required reviewers** and add yourself, so
   each PyPI upload waits for your approval; under **Deployment branches and tags** choose
   **Selected branches and tags** and add the tag rule `v*`. Create `testpypi` too (no reviewer
   needed).
2. **Rules** > **Rulesets** > **New tag ruleset**: target tags matching `v*`, restrict creations,
   updates and deletions, with yourself (Repository admin) in the bypass list. Only you can then
   push a release tag.
3. **Actions** > **General** > **Workflow permissions**: **Read repository contents** (the default);
   the workflows ask for more only where they need it.
4. **Secrets and variables** > **Actions** > **New repository secret** `GITLAB_TOKEN`: a GitLab
   project access token (GitLab project > **Settings** > **Access tokens**) with the role Maintainer
   and the scopes `api` and `write_repository`. It expires: renew it there and here.

### A release

1. Set the version in `CMakeLists.txt`, add its section to `CHANGELOG.md` (rename `[Unreleased]`),
   commit and push. Wait until `CI` and `Release toolchain` pass for that commit (and `Report in
   browsers`, if the report changed).
2. Check the HTML report in Safari, which CI cannot (it tests WebKit, not Safari): on a Mac, run
   `tokstress report` on copies of `tests/fixtures/report_dirs/run` and `.../sweep`, open each
   `report.html` in Safari, and check that the charts draw, tooltips and **Show as table** work, the
   links between the sweep's page and its levels work both ways, and the console (Develop > Show
   Web Inspector) shows no errors. Once more in dark mode.
3. Tag and push the tag: `git tag vX.Y.Z && git push origin vX.Y.Z`.
4. Watch Actions > Release. When it waits at `publish-pypi`, check TestPyPI if you like
   (`uvx --index-url https://test.pypi.org/simple/ tokstress==X.Y.Z --version`), then **Review
   deployments** > **Approve**.
5. Check that `verify-pypi` passed, and <https://github.com/nickKyr/tokstress/releases>. If it failed, its
   error names the step. Not installable yet: **Re-run failed jobs** later. Broken: yank the version on
   PyPI and release a fixed one, since a version cannot be uploaded twice.
