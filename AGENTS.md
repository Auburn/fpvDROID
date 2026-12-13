# Agent collaboration rules

## 1. Source of truth and task scope
- This repository is the shared source of truth. Read this file, relevant project docs, issue/PR discussion and affected code before starting.
- The current fpvDROID codebase is the baseline. Do not re-import, replace or mass-rewrite it.
- Work from an explicit issue, PR or user-approved task. Convert it into a finite feature checklist with acceptance criteria before implementation.
- Inspect existing code and dependencies first; prefer the smallest coherent design that completes the agreed scope.
- Do not silently drop, defer or reinterpret requested features. If a requirement is impossible, unsafe, ambiguous or externally blocked, record why and continue with independent work.

## 2. Required execution strategy: feature-complete, then stabilize
Use two deliberate phases for each task. Do not spend the task polishing isolated pieces while required features remain unimplemented.

### Phase A — Complete the agreed feature set
1. Break the task into a checklist covering every requested behaviour, integration point, platform, diagnostic, documentation item and regression test.
2. Identify dependencies and implement in dependency order. Keep interfaces coherent; temporary stubs are not finished functionality.
3. Implement all in-scope features and tests before declaring the implementation phase complete. Include failure paths, lifecycle/restart behaviour, resource bounds and backward compatibility where relevant.
4. Integrate the pieces into the real application and build targets. Do not stop at a helper, prototype, mock, UI-only change or isolated unit test when end-to-end behaviour is required.
5. Keep changes scoped. Do not add unrelated features or expand into later milestones without approval.
6. Maintain a checklist in the task/PR notes. Mark each item implemented, omitted by agreement, or blocked, with paths/evidence.

A quick compile or targeted test during implementation is encouraged to catch structural mistakes early. It does not replace the feature-complete phase or justify broad polishing while agreed features remain missing.

### Phase B — Stabilize until checks pass
1. Once the agreed feature checklist is implemented, run the full relevant validation matrix: formatting/lint, build, unit tests, integration/replay tests, sanitizers, platform builds and packaging as applicable.
2. Fix failures instead of merely reporting them. Classify each as a source defect, test defect, environment/service failure, flaky test or external dependency issue.
3. After each fix, rerun the failing check and relevant regressions. Then rerun the complete required matrix on the final exact commit.
4. Continue the fix-and-rerun loop until all applicable checks pass. Do not stop at the first diagnosable and fixable error.
5. If a check is blocked by a verified external issue (service, credentials, hardware or upstream dependency), finish all other work, retry when reasonable, capture exact evidence and state the blocker. Do not call the task fully validated.
6. Never weaken, delete, skip or relax tests, compiler warnings, sanitizers or CI requirements merely to get a green result. Change a test only when its expectation is demonstrably wrong, and explain why.
7. Validate the final commit SHA, not an earlier head. Report which checks ran on that exact SHA.

## 3. Engineering priorities
- Prioritize stable acquisition, low latency, correct video decoding, synchronization and low resource use.
- Avoid unnecessary dependencies, allocations, copies, threads and abstraction layers.
- Preserve existing single-receiver behaviour and public interfaces unless explicitly changed by the task.
- Separate verified facts, measured results, assumptions and hypotheses.
- Consider concurrency, ownership/lifetime, bounded memory, error handling, lifecycle and recovery—not only the happy path.
- Keep hardware measurements distinct from simulation, replay and host-only tests.

## 4. Roles and optional contributors
- The Orchestrator and Reviewer are the required execution path. They must progress implementation, validation, review and integration without external model sessions.
- Qwen is an independent reviewer where assigned; review does not replace implementation ownership.
- Claude is optional, best-effort research only. Availability, token budget, response time or completion must never block implementation, CI, review, release or merge.
- Give advisory agents bounded assignments with explicit questions and concise handoffs. Prefer findings, risks and references over overlapping edits.
- If an advisory agent stops or exhausts its token budget, reclaim the task, record useful partial findings and continue. Never wait indefinitely.

## 5. Efficient task execution
- Before editing, inspect task context, branch/head, working tree or PR diff, related issues, existing tests and CI. Avoid repeating work already present.
- Make a dependency-ordered plan and identify files/components likely to conflict.
- Prefer one coherent implementation pass across required components over repeated speculative rewrites.
- Keep a running list of missing features, known defects and validation results.
- Give each implementation area one clear owner. Delegate only independent research or review; avoid parallel agents editing the same files.
- Do not ask the user questions that repository evidence can answer. Ask only when a genuinely blocking product decision is missing.
- Search before creating duplicate issues, PRs, tests or documentation. Update the existing source of truth.
- Keep commits focused and descriptive. Never commit generated build artefacts, secrets, credentials or local environment files.

## 6. Git workflow and review
- Work on an assigned task using a dedicated branch and focused PR.
- Never commit directly to `main`, force-push, overwrite another agent's work or bypass branch protection.
- A PR author must not approve their own PR. Obtain independent review before merging.
- Reviewers inspect the actual diff and exact head SHA, tests, platform impact, latency/resource impact, licensing and documentation.
- Do not merge solely because an author reports completion. Verify evidence independently.
- Do not merge draft PRs or PRs with unresolved required checks/reviews. If permissions or protections block integration, report the blocker.

## 7. Upstream and licensing
- Before reusing code, algorithms, documentation or substantial design material, identify source repository, author, license and exact commit/branch/release.
- Verify that the license permits the intended use and comply with its conditions.
- Preserve required copyright and license notices; distinguish original work from adaptations.
- Update `THIRD_PARTY_NOTICES.md` in the same PR that introduces or materially adapts third-party material.
- If licensing is absent, unclear or incompatible, do not copy the material; report the issue.

## 8. Definition of done
A task is COMPLETE only when:
- Every agreed in-scope feature is implemented and integrated, or explicitly accepted as out of scope.
- Relevant tests cover success, failure, lifecycle and compatibility paths.
- The applicable validation matrix passes on the final exact commit, or every remaining external blocker is documented and status is PARTIAL/BLOCKED.
- Documentation and handoff information are updated.
- The diff is focused, reviewable and has no known unaddressed defect.

Code written, a PR opened or one passing test is not sufficient for completion.

## 9. Required handoff format
Every task report must include:
- TASK ID
- STATUS: COMPLETE / PARTIAL / BLOCKED
- FEATURE CHECKLIST: implemented items and omissions
- IMPLEMENTATION: exact paths and commit SHA(s)
- VALIDATION: commands/check names, exact-head results and failures
- FIXES: failures investigated and resolutions
- EXTERNAL BLOCKERS: evidence and remaining work, or "None"
- CONCERNS: risks, assumptions and hardware-only acceptance still required
- HANDOFF: next concrete action, or "Ready for independent review"

Be concise, factual and reproducible. Never claim a command, test, review or hardware validation that was not actually performed.
