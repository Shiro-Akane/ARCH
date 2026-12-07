# CUDA execution and parity tests

These tests exercise production CUDA launchers and compare shared operations
with host execution or independent references. Use the responsibility index
below to find a focused check; CMake defines target names and optional
dependencies centrally.

| Responsibility | Useful entry points |
|---|---|
| Availability, policy and factory selection | [compile probe](runtime/test_cuda_compile_probe.cu), [policy resolution](runtime/test_cuda_policy_resolution.cu), [mainline authority](runtime/test_mainline_authority.cpp) |
| Hydro state, flux and dispatch | [leaf parity](hydro/test_hydro_leaf_parity.cu), [hydro dispatch](hydro/test_hydro_dispatch.cu), [multiblock hydro](hydro/test_cuda_multiblock_hydro.cu) |
| EOS views, ownership and failures | [EOS parity](microphysics/eos/test_eos_host_device_parity.cu), [table owner](microphysics/eos/test_tabular_free_energy_owner.cu), [native table owner](microphysics/eos/test_native_tabular_owner.cu), [completed strict tables](microphysics/eos/test_tabular_completion_device.cu), [hydro failure](hydro/test_hydro_eos_failure.cu), [burn failure](microphysics/burn/test_burn_eos_failure.cu) |
| AMR transactions and migration | [transaction](amr/test_cuda_regrid_transaction.cpp), [migration](amr/test_cuda_regrid_migration.cu), [composition](amr/test_cuda_amr_composition.cu), [store lifecycle](runtime/test_cuda_store_lifecycle.cpp) |
| AMR indicators, ghosts and boundaries | [indicators](amr/test_refinement_indicators.cpp), [exchange](amr/test_cuda_amr_exchange.cpp), [boundary parity](grid/test_boundary_plan_parity.cu) |
| Host-staged MPI transport | [Runtime integration](amr/test_cuda_mpi_runtime.cpp), [same-level staging](amr/test_cuda_mpi_staging.cu), [Host topology fixture](amr/CudaMpiStagingPlan.cpp); two ranks, local device storage, bitwise fields/slots/corners; application MPI remains gated |
| Geometry and diffusion | [metric cache](grid/test_grid_metrics_cache.cu), [geometry witnesses](grid/test_curvilinear_geometry_smoke.cu), [RKL core](numerics/test_diffusion_rkl_parity.cu), [Tabular diffusion failures](numerics/test_diffusion_rkl_tabular.cu), [multiblock diffusion](numerics/test_cuda_multiblock_diffusion.cu) |
| Burn algorithms and controller | [thermal math](microphysics/burn/test_burn_thermal_math.cu), [derivatives](microphysics/network/test_network_derivative.cu), [policy parity](microphysics/burn/test_burn_policy_parity.cu), [controller parity](microphysics/burn/test_burn_controller_parity.cu), [multiblock burn](microphysics/burn/test_cuda_multiblock_burn.cu) |
| Sparse solve and continuation | [cuDSS solver](microphysics/linalg/test_cudss_sparse_solver.cpp), [sparse batch](microphysics/linalg/test_sparse_be_nr_batch.cu), [burn factory](microphysics/linalg/test_cuda_sparse_burn_factory.cpp) |
| Generated networks, weak rates and NSE | [generated math](generated/test_generated_network_math.cu), [sparse integration](generated/test_generated_sparse_burn.cpp), [weak factory](generated/test_generated_weak_factory.cu), [weak trajectory](generated/test_generated_weak_trajectory.cu), [built-in NSE](microphysics/network/test_network_nse_device.cu), [generated NSE witnesses](generated/test_generated_nse_device.cu) |
| Reductions and checkpoint comparison | [compensated sum](numerics/test_compensated_sum.cu), [reduction contract](runtime/test_cuda_reduction_contract.cu), [checkpoint comparator](../host/io/test_cuda_single_level_validation.cpp) |

[CMakeLists.txt](../../CMakeLists.txt) defines the executable targets and optional
dependencies. [Network validation](../../validation/README.md#burning-and-networks) supplies
the generated-package setup. The shared [math witnesses](../math/README.md) and
[fixtures](../fixtures/README.md) own reusable test data.

The two RKL sources form one `arch_cuda_diffusion_rkl_parity` executable and
one `diffusion_rkl_parity` CTest. The core owns frozen references, shared
assertions, the failure counter and main; the Tabular source owns the 3D/4D
EOS failure/recovery checks. Their [test-private support](numerics/DiffusionRklTestSupport.cuh)
holds device fixture ownership once. Core-only test edits rebuild that source;
common diffusion or support header edits still rebuild both. Run the complete
existing CTest to retain all checks.

An individual test checks its stated contract. Full application coverage,
sanitizer results and combined acceptance are recorded in
[Validation](../../validation/README.md).

### Burn policy parity

[Policy parity](microphysics/burn/test_burn_policy_parity.cu) owns the burn
network/ODE routes and the controller status routes, with the workspace,
driver-leaf and handoff helper witnesses. `burn_policy_parity_matrix_aprox13`,
`..._aprox19`, `..._aprox21` and `..._iso7` each group the BE_NR/BD/ROS4 routes
of one network, and `burn_policy_parity_status_matrix` groups the three
controller status routes; `burn_policy_parity_helpers` keeps the helper
witnesses. Every grouped subcase still runs in its own fresh CUDA context with
the frozen fixtures and the unchanged ULP/error budgets, and a failing subcase
names the original route while the remaining routes still run. For focused
diagnosis the binary keeps the single-route CLI, e.g.
`arch_cuda_burn_policy_parity aprox19.ros4`, `... status.bd`, `... helpers` or
`... workspace_alias`. The backend `cuda_backend_burn_*` entries are unchanged.

The generated sparse trajectory harness accepts optional `--storage-cells FIRST SECOND`
and `--pool-cells COUNT`; defaults remain 2/3 cells and a requested pool of 2.
Non-default transcripts identify those controls and retain the same three ODE
methods and numerical budgets. Completed production checks and separate
experimental-provider capacity results are indexed in the
[HPC-CUDA campaign summary](https://github.com/Shiro-Akane/ARCH/blob/v1.4.1/validation/backend/results/hpc-cuda-optimization/README.md).

The mpi_cuda_mixed_2 mode of [the Runtime witness](amr/test_cuda_mpi_runtime.cpp) covers a two-rank, five-leaf Cartesian ghost exchange. It retains the original CUDA AMR arithmetic tolerance and rejects stale flux-plan identity before Device mutation. The ghost mode itself does not validate a GPU Hydro macrostep.

The mpi_cuda_flux_2 mode uses the same five-leaf fixture for native GPU source-face capture, the existing MPI FluxRegister protocol, and original CUDA reflux. Six layouts cover 1/4/37 species and outflow/periodic boundaries. A zero-weight stage and three nonzero weights test registration against original Host flux/reflux, with failed and repeated completion checks. These are repeated Euler operator evaluations on fixed input, not RK macrosteps or Device rollback acceptance. The separate macro witness below qualifies Runtime flux preparation; application preflight remains gated.


The mpi_cuda_macro_2 mode executes the original Runtime macro transaction and
Euler/RK2/RK3 scheduler with CUDA HLLC/PCM/IdealGas. Eighteen layouts cover
1/4/37 species and outflow/periodic boundaries on the same five-leaf topology.
Each layout accepts 16 consecutive steps against the original serial CPU
integrator and rejects 15 injected failures, retrying the same Runtime without
reseeding. Current uses the existing 2e-13 arithmetic gate; periodic conserved
integrals use the original CPU 2e-11 absolute plus 2e-12 relative gate.
Recovery checks all three Device slots and Host mirrors bitwise, along with
ledger, flux receipt, boundary context, physical clock, and storage generations.
Issued scheduler identities remain monotonic. The failures include completed
stage writes, post-reflux rotation, invalid density/composition, interval and
owner errors, plus forbidden field materialization and topology mutation.
This is native single-node, shared-GPU acceptance; migration, dynamic regrid,
distributed output/restart and application capability are separate gates.


The mpi_cuda_ownership_2 mode reuses Runtime ownership migration for evolved
Device state. Eighteen layouts each transfer one fine leaf out and back five
times, reject five preparation phases, and accept six physical steps against
the original serial CPU macrostep. All three resident slots, including padding,
are preserved bitwise; stale leases fail after commit and candidate/retirement
resources drain after either abort or commit. Host mirrors remain nonauthoritative.
The original pool capacity is six per rank, twelve globally. The store lifecycle
tests also cover explicit and RAII abort after retirement-event preparation.
This qualifies native ownership transfer; dynamic regrid and application opening
remain separate gates.


The native MPI Runtime witness also registers mpi_cuda_regrid_2. It combines
the original Device indicators, level-two refine/coarsen, ownership migration,
sibling colocation and five accepted macrosteps. Both ranks inject failures at
seven preparation phases; original Host mirrors, Device slots, identity leases
and resource counters must survive rejection. The application startup/output
boundary is qualified separately in the MPI GPU/AMR development record.
