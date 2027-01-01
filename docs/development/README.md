# Contributing to ARCH

Start with the [implementation ownership map](ImplementationOwnership.md). CPU and CUDA use shared numerical and physical implementations; backend code manages execution and storage. Studio separates its Electron window, native Host service and browser interface.

## Find the implementation

The [SRHD plan](SrhdImplementationPlan.zh-CN.md) links the [design and baseline](SrhdDesignBasis.zh-CN.md) to the original acceptance criteria and current coverage.

- Check [Newtonian state access](SrhdStateAcceptance.zh-CN.md), [CPU SRHD and stellar matter](SrhdCpuAcceptance.zh-CN.md), [heat conduction](SrhdHeatConduction.zh-CN.md) and [switching models](SrhdSwitchAcceptance.zh-CN.md) for the physics.
- Check [build and runtime costs](SrhdBuildAcceptance.zh-CN.md), [device qualification](SrhdCudaAcceptance.zh-CN.md) and [build selection and installation](SrhdIntegrationAcceptance.zh-CN.md) for deployment.
- See [Studio model selection and Run publications](SrhdStudioAcceptance.zh-CN.md) for display boundaries and runtime evidence.
- Read the [implementation review](SrhdReview.zh-CN.md) and [build and Newtonian comparisons](SrhdRegression.zh-CN.md) for measured costs, shared CPU and CUDA routines, and limits of the evidence.

| Area | Entry point | Relevant checks |
| --- | --- | --- |
| Build and dependencies | [Build guide](../guides/Build.md), [CMake](../../cmake/README.md) | Configure, affected targets and incremental builds on the selected toolchain |
| Configuration and API | [Input contract](ConfigurationContractPlan.zh-CN.md), [API](../../src/api/README.md), [Reference](../Reference.md) | Missing/invalid input, schema and request/response tests |
| Physics and numerics | [Source map](../../src/README.md), [ownership](ImplementationOwnership.md), [physics](../physics/README.md) | Independent references, conservation, convergence and Host/Device checks |
| AMR and execution | [AMR](../../src/amr/README.md), [driver](../../src/driver/README.md), [CUDA](../../src/cuda/README.md) | Schedule, state transactions, failure handling and resource limits |
| Files and continuation | [I/O](../../src/io/README.md), [restart](../../validation/README.md#io-and-restart) | Atomic publication, identity rejection and continuation comparisons |
| Studio | [Source boundaries](../../studio/README.md#source-layout), [tests](../../studio/tests/README.md) | Typed contracts, process lifecycle, file operations and desktop behavior |
| Documentation | [Writing guide](CommentAndDocumentationStyle.md) | Accurate examples, translations, images and links |

## Integration history

### CUDA scheduling and execution preflight

The changes based on [36babe080](https://github.com/Shiro-Akane/ARCH/commit/36babe080) and [c605abae8](https://github.com/Shiro-Akane/ARCH/commit/c605abae8) apply resource-aware Ninja scheduling to the existing CUDA targets. Keep the original archive order and the backend and driver completion barriers. With a later target split, assign each measured target to its pool at its new declaration and register the pools only once.

[PR #37](https://github.com/Shiro-Akane/ARCH/pull/37) also took the [build and runtime diagnostics](../../src/api/docs/EXECUTION_PREFLIGHT_API.md) and output setup after preflight from [55416903c](https://github.com/Shiro-Akane/ARCH/commit/55416903c). That change on main retained Newtonian execution, effective configuration v1 and checkpoint v7. [PR #36](https://github.com/Shiro-Akane/ARCH/pull/36) only updated the Studio lockfile and license inventory.

[PR #38](https://github.com/Shiro-Akane/ARCH/pull/38) updated the Studio manifest, lockfile and license inventory on main after the comparison baseline was frozen. Its override is scoped to glob under @electron/asar 4.3.4. Keep that dependency change when integrating. The solver comparison uses [bbfbca546](https://github.com/Shiro-Akane/ARCH/commit/bbfbca5466983c2c9be9188be54909fb3d3eeba7).

### Model selection and state on `physics/srhd`

[ace6b48a8](https://github.com/Shiro-Akane/ARCH/commit/ace6b48a8) merged those main changes into this branch. The model registry, State contracts, CPU and CUDA SRHD implementations and Studio volume rendering remain on this branch. Keep the scheduling and preflight changes when integrating. The [solver entry](../../src/driver/SolverDispatch.cpp) opens output for a fresh Newtonian run after preflight and checks a restart before opening output. An SRHD run validates its initial state or restart before opening output.

## Verify a change

The [test guide](../../tests/README.md) lists engineering checks. [Validation](../../validation/README.md) provides scientific inputs, references, error budgets and results. Select checks that exercise the changed behavior and its failure paths. Mathematical changes require independent scientific references as well as backend comparisons; preserve the accepted tolerances and physical definitions.

Measure build or runtime optimizations using the same source, configuration, input and hardware. Distinguish cold, incremental and no-op builds. Record runtime variability and peak memory alongside the numerical result. The [CUDA standard](CudaReleaseStandard.md) describes backend acceptance, and the [CI guide](../../.github/workflows/README.md) describes hosted coverage.

## Maintain documentation

Usage belongs in [guides](../guides/README.md), public settings in the [Reference](../Reference.md), and implementation reasoning beside its owner. Keep reusable scientific results and their reproductions in [Validation](../../validation/README.md). Finished task plans, intermediate status reports and local debugging logs belong outside the distributed documentation.

Describe present behavior and explain the choices a reader needs to make. Update both languages when changing commands, supported configurations or parameter meanings.

## Review and reporting

Use the [reporting guide](../guides/Reporting.md) for a small reproducer, source revision, command, expected result and relevant logs. [CODEOWNERS](../../.github/CODEOWNERS) identifies reviewers. Submit changes through a pull request.

Before publishing source or history, scan it using the repository's [.gitleaks.toml](../../.gitleaks.toml):

```bash
gitleaks git --log-opts="--all --diff-merges=separate" --config .gitleaks.toml --redact .
gitleaks git --pre-commit --staged --config .gitleaks.toml --redact .
```

Keep credentials, raw research output and full local diagnostic logs out of commits and distribution archives.
