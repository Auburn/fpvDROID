# Agent workflow

Read [`AGENTS.md`](../AGENTS.md) before starting. It is the authoritative source for engineering, implementation, validation and Git rules.

## Standard execution loop

1. **Understand:** inspect the issue/PR, branch and exact head, relevant code/docs/tests, CI configuration and existing work.
2. **Plan:** convert the request into a complete, finite feature checklist. Identify dependencies, acceptance criteria, owners and likely file conflicts.
3. **Implement all features:** complete the agreed end-to-end scope in dependency order, including integration, failure paths, lifecycle handling, diagnostics, documentation and regression tests. Do not stop at stubs or isolated helpers.
4. **Stabilize:** after the feature checklist is implemented, run the relevant validation matrix. Fix every actionable failure and repeat failing checks plus regressions. Continue until all applicable checks pass.
5. **Verify:** rerun the full required matrix on the final exact commit SHA. Separate source defects from verified service/environment or hardware blockers.
6. **Handoff:** report checklist, changed paths, commit SHA, exact tests/results, fixes, blockers and next action using the format in `AGENTS.md`.

Targeted builds during implementation are encouraged to catch structural mistakes early. They do not replace the feature-complete phase or final stabilization pass. Never weaken checks to make CI green.

## Roles

Current ownership and assignments are maintained in [`DISPATCH.md`](DISPATCH.md):

- **ChatGPT Orchestrator:** task breakdown, implementation, integration and progress ownership.
- **ChatGPT Reviewer:** independent exact-head CI, regression, licensing and merge-readiness verification.
- **Qwen Reviewer:** independent DSP/fusion and code review when assigned.
- **Claude Contributor:** optional, best-effort research only; never a critical-path dependency.

The Orchestrator and Reviewer are the required execution path. Give each task one implementation owner; delegate bounded, independent research/review work rather than overlapping edits.

## Agent orders and results

- `orders/` contains scoped assignments, constraints and acceptance criteria.
- `results/` contains evidence-backed findings and handoff reports.
- An order is an assignment, not proof that an agent has started or completed it.
- The repository is the shared source of truth. Record durable decisions and results in the relevant issue/PR or repository file.
- Do not wait for an unavailable model session. Reclaim its work and continue.
