---
name: implement-spec
description: Implement this project from docs/problem_statement.md. Design first (docs/design.md + PlantUML), pause for review, then implement with tests and benchmarks while keeping hooks and CI green. Use when the user says "implement the spec", "start the project" or runs /implement-spec.
---

# Implement the problem statement

Follow CLAUDE.md for all tooling and style rules. Work in these phases and do not skip ahead.

## Phase 1: Understand
1. Read `docs/problem_statement.md` completely. If Role, Context, Task, Constraints, Output format or
   Acceptance criteria are empty or contradictory, list the gaps and ask before continuing.
2. Read the current code layout (`include/`, `src/`, `tests/`, `benchmark/`) so changes fit it.

## Phase 2: Design (then STOP)
1. Fill in `docs/design.md`: components and interfaces, data flow, key decisions with alternatives,
   performance plan, test plan, open questions.
2. Update `docs/diagrams/architecture.puml` (components) and `docs/diagrams/sequence.puml` (main flow).
   Add more `.puml` files if useful. Keep them valid PlantUML.
3. List any new dependencies and how they are added (`vcpkg.json` + `find_package`).
4. Summarise the design in 5-10 lines and ask the user to review. Wait for approval.

## Phase 3: Implement
1. Replace the example component with the real one; keep the standard layout.
2. Write unit tests alongside the code, covering every acceptance criterion and the edge cases.
3. Add benchmarks for the performance-critical paths, following the convention in `benchmark/README.md`.
4. After each meaningful step run:
   `cmake --build --preset dev && ctest --preset dev` and `pre-commit run --all-files`.

## Phase 4: Verify and report
1. Run the push checks: `pre-commit run --all-files --hook-stage pre-push`.
2. Run the benchmarks and `benchmark/analyze.py`; include the speedup table in your report.
3. Update `README.md` (usage, examples) and tick the acceptance criteria in the problem statement.
4. Report: what was built, test and coverage status, benchmark results, open issues, suggested next step.
