# Tooling contract tests

Maintained build, runner, identity, resource and documentation contracts live
here. Run the complete entry from the repository root without a GPU:

```bash
python3 -B tests/tooling
```

The entry rejects empty, failed or skipped suites and is shared by CI and the
single `tooling_contracts` CTest. Discovery still selects every `test_*.py`;
individual Python modules remain available for focused diagnosis. The sparse
transcript parser controls moved here with their original assertions.

Install NumPy and h5py for the checkpoint and microphysics protocol tests. The
Tooling CI job installs these dependencies; no CUDA compiler or GPU is required.

| Function | Regression controls | Repository check |
| --- | --- | --- |
| Change selection | [Scope cases](build_tools/test_ci_results.py) use actual Git commits for mixed changes, renames, deletions and unknown paths. | `tools/check_ci_results.py --scope` decides whether each workflow lane runs. |
| Report completion | [Report cases](build_tools/test_ci_results.py) distinguish missing inventory entries, incomplete TAP and completed failures. | CPU compares its CTest inventory with JUnit. Studio checks the complete Node TAP report. |
| Architecture | [Ownership cases](architecture/test_audit_architecture.py) exercise allowed and rejected source, include and build relationships. | `python3 tools/audit_architecture.py .` scans the current tree. |
| Documentation | [Link cases](architecture/test_documentation.py) cover maintained pages, Unicode headings, missing files and broken anchors. | `python3 tools/check_documentation.py .` checks the current Markdown pages. |

- CUDA-image and compile-memory tests check build metadata, not GPU execution
  or measured compilation performance.
- Backend, restart, provenance and input tests exercise validation protocols.
- Resource-guard tests check process ownership, interruption and memory limits.
  Linux `/proc`, pidfd and child-subreaper support are needed for full coverage.
- Network-generator tests exercise generation contracts and rejection paths;
  actual nuclear trajectories belong to network Validation.

The tested implementation lives in [tools/](../../tools/README.md) or its owning
Validation module. Fixed protocol inputs live in
[fixtures/validation_provenance/](../fixtures/validation_provenance/README.md),
outside runtime results. These unit tests check the validation machinery; they
do not establish scientific accuracy.

## Coupled validation controls

The microphysics tests check case selection, conservation accounting, process
failure handling and timing summaries. Large-network tests check manifests and
measurement accounting without generating or compiling a network. Scientific
trajectories are run separately through the corresponding Validation entry points.
