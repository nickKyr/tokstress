# Packaging: Python wheels

tokstress is published on PyPI as binary wheels, like ruff or cmake: a wheel contains only the
`tokstress` executable, which pip installs as a script, so `pip install tokstress` puts the real
executable on `PATH`. There is no Python shim and no Python API, and one wheel per platform serves
every Python version (`py3-none-<platform>`). There is no sdist.

| Platform | Wheel tag | Built by |
|---|---|---|
| Linux x86-64, glibc 2.28+ | `py3-none-manylinux_2_28_x86_64` | CI job `wheel-linux` (tags; manual on `main`, then run `wheel-test`) |
| macOS arm64, 11.0+ | `py3-none-macosx_11_0_arm64` | `./packaging/build-macos-wheel.sh` on a Mac |

`pyproject.toml` drives the build with scikit-build-core, using the same `CMakeLists.txt` as every
other build (Release; on Linux, libstdc++ and libgcc linked statically). vcpkg's dependencies are
linked statically, so the executable needs only the C library (Linux) or the system (macOS).

## Version

The version is set in one place: `project(tokstress VERSION x.y.z)` in `CMakeLists.txt`. The wheel's
version is read from there (`[tool.scikit-build.metadata.version]`), `tokstress --version` prints
it, and a test checks that the two agree. To release, change it there, add the section to
`CHANGELOG.md`, commit, and tag `vx.y.z`.

## Building the macOS wheel

```bash
./packaging/build-macos-wheel.sh
```

It needs the Xcode command line tools, `uv` (`brew install uv`) and `VCPKG_ROOT`. It builds
`dist/tokstress-<version>-py3-none-macosx_11_0_arm64.whl`, checks with delocate that the executable
needs no library outside macOS, then installs the wheel in a throwaway environment and runs
`tokstress --version`. vcpkg's libraries are built for macOS 11.0 with the triplet in
`vcpkg-triplets/arm64-osx-wheel.cmake`; the first run takes a while, later ones use vcpkg's cache.

## Publishing

CI's `publish-testpypi` and `publish-pypi` jobs upload the Linux wheel with PyPI's trusted
publishing: the job gets an OIDC token from GitLab (`id_tokens`), and twine exchanges it for a
short-lived upload token. No password or API token is stored in GitLab. Both jobs are manual and
run only after `wheel-test` passed; `publish-pypi` exists only in tag pipelines, `publish-testpypi`
in tag and `main` pipelines (it skips files already uploaded, since a version can be uploaded only
once).

### One-time setup on PyPI

Do this on both <https://pypi.org> and <https://test.pypi.org>; they are separate sites with
separate accounts.

1. Create an account and enable two-factor authentication.
2. The project does not exist yet, so add a *pending* publisher: account menu > **Publishing** >
   **Add a new pending publisher** > **GitLab**, with:

   | Field | PyPI | TestPyPI |
   |---|---|---|
   | PyPI project name | `tokstress` | `tokstress` |
   | Namespace | `NikolausK` | `NikolausK` |
   | Project name | `tokstress` | `tokstress` |
   | Top-level pipeline file path | `.gitlab-ci.yml` | `.gitlab-ci.yml` |
   | Environment name | `pypi` | `testpypi` |

   The environment must match the job's `environment:` exactly. A pending publisher does not
   reserve the name: if someone else registers `tokstress` first, it is void. After the first
   upload it becomes the project's normal publisher (project > **Manage** > **Publishing**).
3. On GitLab, protect the release tags (**Settings > Repository > Protected tags**, e.g. `v*`, for
   Maintainers), since any tag pipeline can run `publish-pypi`.

Trusted publishing works only for GitLab.com, not for self-managed GitLab instances.

### A release

1. Push the tag; the pipeline builds and tests the wheel.
2. Run `publish-testpypi`, then check: `uvx --index-url https://test.pypi.org/simple/ tokstress --version`.
3. Run `publish-pypi`.
4. Upload the macOS wheel to the same release from your Mac. Trusted publishing works only from CI,
   so this needs an API token scoped to the `tokstress` project (PyPI > **Account settings** > **API
   tokens**), entered at twine's prompt (user `__token__`) or kept in the system keyring:

   ```bash
   ./packaging/build-macos-wheel.sh
   uvx twine upload dist/tokstress-*-macosx_*.whl
   ```

   Until it is uploaded, `pip install tokstress` on a Mac finds no wheel for that version.
