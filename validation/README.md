# ARCH verification and validation

[中文](README.zh-CN.md) · [Build and select tests](../docs/guides/Build.md) · [Supported platforms](../docs/releases/PlatformSupport.md)

To check a result, find the section for the physics you ran. Each section points to an input, a reference and the error or physical quantity used for comparison. The quoted measurements apply to the recorded source, build, backend and input. The v1.4.1 tag preserves the previous run records, including failed checks. [Versioned validation records](https://github.com/Shiro-Akane/ARCH/tree/v1.4.1/validation)

## Running a check

Configure a test-enabled build using the build guide. List the registered cases with `ctest --test-dir build-cpu -N`. Run a named case with `ctest --test-dir build-cpu -R '^shared_stage_scheduler$' --output-on-failure`. Substitute the path to the configuration under test. For a CPU/CUDA application comparison, use the CUDA-enabled ARCH and checkpoint comparator from the same build. Select a new local output directory for each run. Python scientific checks use NumPy and h5py. [Application matrix and CLI](backend/README.md) · [Qualification criteria](../docs/development/CudaReleaseStandard.md)

```sh
python3 tools/validate_backend_results.py --manifest validation/backend/cases.json \
  --arch build-cuda/bin/ARCH --checkpoint-validator build-cuda/arch_cuda_single_level_validation \
  --source-root . --build-dir build-cuda --output-root build/validation/backend
```

Record the source revision and working-tree identity, binary, toolchain, backend, input and table hashes, grid, physical time or accepted step, reference and error metric. Preserve exit status, repairs, exclusions and failed controls with the result. The module CSVs provide compact reference measurements. Provenance comments in canonical parameter files name their original module guides at the v1.4.1 tag. The input bytes stay identical. [Case reporting template](CASE_TEMPLATE.md)

## Hydrodynamics

The periodic entropy wave has exact translated finite-volume cell averages at $t=0.1$. PCM, MUSCL and PPM run at 64, 128 and 256 cells. The recorded PPM 256-cell density L1 error is `9.73123e-10` on both backends. Sod checks the exact Euler Riemann solution. Planar Sedov checks the self-similar profile at $t=0.1$, including positive density and pressure, a shock within three cells and final L1 order at least 0.5. The integral conservation and reference quadrature budgets are `1e-10`. [Inputs](hydro/inputs) · [Metrics](hydro/metrics.csv) · [Sedov reference](hydro/sedov_reference.py) · [Independent time integration](hydro/time_reference.py) · [Roe flux reference](hydro/roe_reference.py)

## Special relativistic hydrodynamics

For transverse shock tubes, [compare exact cell averages](../docs/development/SrhdCpuAcceptance.zh-CN.md#含横向速度的精确波系) on uniform and changing grids, including a rotation of the two tangential velocities.

The [CPU qualification](../docs/development/SrhdCpuAcceptance.zh-CN.md) covers ideal gas dynamics, conservative mesh transfers and stellar reactions. For one-dimensional heat transport, see the [independent references and error budgets](../docs/development/SrhdHeatConduction.zh-CN.md). Run the [model switch checks](../docs/development/SrhdSwitchAcceptance.zh-CN.md) to exercise BurnGradient, same-model restarts and Studio with real files. [CUDA qualification](../docs/development/SrhdCudaAcceptance.zh-CN.md) covers SRHD device execution, recovery, mesh transfers and CPU comparisons. With `CMAKE_EXPORT_COMPILE_COMMANDS=ON`, run `python validation/srhd/build_graph.py BUILD_DIR MODEL` after building ARCH. Replace MODEL with NEWTONIAN, SRHD or BOTH. Append `--srhd-cuda` when the executable must include the SRHD device solver.

Use a fresh prefix for the Runtime install. From the same source tree, run `python validation/srhd/installed.py PREFIX MODEL`. This checks the actual asset bytes, licenses, installed examples and an evolution for each enabled model. See the [integration record](../docs/development/SrhdIntegrationAcceptance.zh-CN.md) for executable checks and limits.

The [Studio tests](../studio/tests/README.md) include a managed Run with checkpoints and a 3D native volume check. The [Studio acceptance record](../docs/development/SrhdStudioAcceptance.zh-CN.md) separates model availability, actual execution, display sampling and raw file queries.

## Diffusion

The decaying periodic tracer provides an analytic species-diffusion reference at $t=0.1$. The committed 64-, 128- and 256-cell inputs exercise RKL1 and RKL2. In the RKL2 256-cell measurement the L1 error was `3.03238e-7` and the final observed order was 2.00005 on both backends. The manifest requires tracer fractions in [0, 1], L1 error at most `1e-5` and relative mean drift at most `1e-12` in both series. RKL1 also bounds L∞ by `1e-5`. RKL2 requires final-pair L1 order at least 1.8. CPU/CUDA field comparison uses relative `5e-10` and absolute `2e-12`. `rkl_repair_weights` tests stage repair weights and `diffusion_rkl_parity` exercises device execution when registered. [Inputs](diffusion/inputs) · [Metrics](diffusion/metrics.csv) · [Runtime cases](backend/cases.json)

## Equation of state

Check derivatives and inversion against an independent reference within the table domain. Keep native table identity, axes and closure terms with the result. The compact EOS table includes rejected HShen reconstruction diagnostics, including 32,514 nonpositive reconstructed squared sound speeds in the reported sample. Accepted normalized tables and Helmholtz controls have their own source ranges and do not qualify that reconstruction. [EOS measurements](eos/metrics.csv) · [Helmholtz reference](eos/helm_reference.py) · [Table assets](../EOS_toolkit/README.md)

## Burning and networks

For the aprox13 one-zone application the BE-NR, BD and ROS4 cases compare independent energy accounting and final abundances. All six CPU/CUDA runs had abundance-sum residual at most `2.221e-16`. Independent ODE convergence and NSE composition are separate controls. For the 24-step Cellular benchmark, ENUC passed its `5e-9` relative plus `5e-12` absolute budget at all 25 checkpoints. Generated-network qualification keeps its prescribed endpoint and the independent weak/equilibrium data. The weak-network loose-control error `3.3556e-6` failed its original `1e-7` limit. In the v1.4.1 sparse audit31 run, memcheck covered `1e-10 s` and racecheck sampled `1e-12 s`. Both used field and limiter budgets of `2e-10` and `2e-8` respectively. [Sanitizer profile used for that run](https://github.com/Shiro-Akane/ARCH/blob/v1.4.1/validation/backend/results/final-first-law-20260907/run_sanitizers.py) · [Inputs](burn/inputs) · [Metrics](burn/metrics.csv) · [First-law runner](burn/replay_first_law.py) · [NSE runner](burn/replay_nse.py) · [Time reference](burn/time_reference.py) · [Weak reference](network/weak_reference.py) · [Sparse validator](network/run_sparse_validation.py) · [Network inputs](network/runtime_cases.json)

## Adaptive mesh refinement

Verify field conservation across restriction, prolongation and reflux against physical volume. The Cartesian 3D replay reads the canonical Sedov case and samples steps 1, 5, 10, 20, 40, 41 and 80 to observe an eight-child refinement, coarsening and renewed refinement. Run `python3 validation/amr/replay_dynamic_3d.py --self-test` for its negative controls. Replace `--self-test` with `--build-dir build-cuda --output-dir build/validation/dynamic-3d` for paired application runs. Cylindrical and spherical cases require matching chart and wall semantics. Their application manifests compare conserved integrals with relative/absolute limits `2e-12`/`2e-11`, and fields with `1e-8`/`5e-12`. Curved-operator reference checks require at least a 3.5-fold error reduction on mesh halving for scalar errors and viscous errors above `1e-10`. Three historical rotating-AMR pairs met their `1e-12` budget. [Cartesian cases](amr/gpu_cases.json) · [Curved cases](amr/gpu_curvilinear_cases.json) · [Geometric reference](amr/geometry_reference.py) · [Viscous convergence checks](../tests/math/geometry/ViscousGeometryCases.h) · [AMR metrics](amr/metrics.csv)

## Gravity

Uniform external acceleration has the exact solution $v=gt$. The recorded RK2/RK3 source tests at $t=0.1$ use an L∞ limit of `1e-12`. They kept density and velocity errors at zero and the energy maximum error at `4.44089e-16`. The Jeans lifecycle runs three dimensions and three output/refinement modes to $t=0.02$, restarting each from $t=0.01$. Its frozen input sets relative mass and total-energy drift limits of `1e-12`, zero repair events and the original Poisson residual target. Run `python3 validation/gravity/gravity_box.py --jeans-uniform-lifecycle --arch build-cpu/bin/ARCH --backend cpu --output build/validation/jeans-cpu`. [Jeans input](gravity/inputs/jens-short-contract.json) · [Jeans measurement](gravity/check_jeans_plot.py) · [Gravity metrics](gravity/metrics.csv) · [Coupled cases](gravity/coupled_cases.json)

## I/O and restart

Compare the checkpoint written at the same physical endpoint in separate processes. Check fields, topology, time-controller state, repair history and continuation timestep. The recorded smooth-advection restart (step 25 to 50) and aprox13 BE-NR restart (10 to 20) had zero field differences and no topology, attribute or timestep mismatches. Plotfile validation separately checks the data exposed for visualization. [Restart metrics](restart/metrics.csv) · [Restart runner](../tools/validate_cuda_amr_restart.py) · [Plotfile contract](backend/plotfile_contract.py)

## Platforms and release scope

Use each build's registered CTest names to distinguish CPU contracts, required real CUDA execution and provider-specific suites. The host/device comparison uses the same physical inputs and original tolerances. Retain sanitizer skips, optional cuDSS capability and limits of each tested chart, EOS and network when quoting a result. The v1.4.1 release records Linux and Windows Run API, Studio and cuDSS test counts, real Sod and DenseLU runs, and the limits of large-network coverage. For SNIaCoupled, the original repeated-AMR failure and the thermal coverage gap remain visible alongside the jointly accepted cases. The hotspot functional endpoint alone does not establish an ignition mechanism. [Platform support](../docs/releases/PlatformSupport.md) · [v1.4.1](../docs/releases/V1.4.1.md) · [CI entry points](../.github/workflows/README.md) · [Low-density qualification](low_density/README.md)
