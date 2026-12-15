# Contributing to tokstress

Thanks for your interest. Bug reports, questions and pull requests are all welcome.

- **Bugs:** [open an issue](https://github.com/nickKyr/tokstress/issues/new/choose) with the bug
  report form. Include `tokstress --version`, the command, and the summary output.
- **Questions and ideas:** [GitHub Discussions](https://github.com/nickKyr/tokstress/discussions).
- **Security issues:** report them privately, never in a public issue; see [SECURITY.md](SECURITY.md).

For anything larger than a small fix, please open an issue or a discussion first, so we can agree
on the approach before you write the code.

## Set up

You need git, a C++20 compiler (recent GCC or Clang) and [uv](https://docs.astral.sh/uv/).
Everything else is installed for your user only, without sudo:

```bash
./scripts/bootstrap.sh          # tools in .venv, vcpkg, the dependencies, the git hooks
source .venv/bin/activate
cmake --preset dev && cmake --build --preset dev
ctest --preset dev -LE slow     # the fast tests; drop -LE slow for all of them
```

Always build through the CMake presets (`dev`, `release`, `bench`, `coverage`); dependencies come
from vcpkg in manifest mode (`vcpkg.json`). To try a change without a GPU, run tokstress against
the bundled mock server: see [Build from source](README.md#build-from-source).

## Making a change

- **Describe new features first.** For a new feature, open an issue or a draft pull request
  describing it before writing the code.
- **Tests.** Every public function gets GoogleTest unit tests in `tests/`, including edge cases
  and error paths. Tests that take long or depend on timing carry the ctest labels `slow`,
  `timing` or `accuracy`.
- **Performance.** tokstress must not distort the latencies it measures, so code on the request
  path needs a Google Benchmark in `benchmark/` and before/after numbers in the pull request; see
  [benchmark/README.md](benchmark/README.md).
- **Style.** C++20, RAII, no raw `new`/`delete`. Formatting is `.clang-format` (4 spaces, 100
  columns) and linting `.clang-tidy`; warnings are errors. CI fails on any clang-tidy finding: fix
  it, or, if the code is right as written, add `// NOLINTNEXTLINE(check)` with the reason on the
  line above.
- **Docs.** If the command line, a config key or an output file changes, update the README, and
  add a line under `## [Unreleased]` in [CHANGELOG.md](CHANGELOG.md).
- **Tooling files.** CI workflows, `.pre-commit-config.yaml`, `CMakePresets.json`, the Dockerfile,
  `.clang-format`, `.clang-tidy` and `scripts/` come from a shared project template. Please leave
  them out of feature pull requests; if one needs to change, say so in an issue.

## Checks

The git hooks run formatting and linting on every commit, and a build with the fast tests on every
push. Run them by hand with:

```bash
pre-commit run --all-files                         # commit checks
pre-commit run --all-files --hook-stage pre-push   # push checks
```

CI runs the same checks, plus the slow tests and a Release build, on Linux. A pull request needs
them green.

### Secrets

The commit hook runs [gitleaks](https://github.com/gitleaks/gitleaks) on the staged changes and
refuses a commit that contains an API key, a token or a private key. There is nothing to install:
`./scripts/bootstrap.sh` (or `pre-commit install`) sets up the hook, and pre-commit downloads and
builds gitleaks on the first commit, which takes a minute once. CI scans the whole history on
every push and pull request.

If it stops your commit:

- **A real key:** take it out of the change and pass it through the environment instead
  (`TOKSTRESS_API_KEY`). If it was ever pushed, revoke it at the provider: removing the commit
  does not take it back.
- **A false positive** (a fake key in a test, an identifier that looks random): add a
  `gitleaks:allow` comment at the end of that line. For a pattern that recurs, add an allowlist to
  `.gitleaks.toml`; for one finding in a file that cannot have comments, add its fingerprint (from
  `gitleaks git -v`) to `.gitleaksignore`.

## Commits and pull requests

- Keep each pull request to one topic, and each commit buildable.
- Commit messages start with a type: `feat:`, `fix:`, `docs:`, `test:`, `bench:`, `refactor:`,
  `ci:` or `chore:`, followed by a short summary of what changes for a user.
- Never commit API keys, datasets or large binaries. Put keys in the environment
  (`TOKSTRESS_API_KEY`) or in an untracked `.env`; the gitleaks hook (see [Secrets](#secrets))
  catches most slips.

## License

By contributing, you agree that your contributions are licensed under the
[Apache License 2.0](LICENSE), like the rest of tokstress.
