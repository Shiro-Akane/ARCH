# ARCH Research and API Reference

Chinese translation: [Reference.zh-CN.md](Reference.zh-CN.md). The English file
is the authoritative source text; interface and behavior changes must be made
here first.

Use this reference when you want to change a parameter or write a case. A *case* defines the initial state, a *policy* selects a numerical method or physical model, and a *backend* runs the calculation on the CPU or GPU. An API contract describes the inputs a call accepts, the results it returns and the assumptions it makes. For a worked example, follow the [Sod case guide](guides/SimulationCase.md).

These terms follow a calculation from the grid to the updated fluid state:

- A **mesh** divides the continuous space into discrete cells.
- **Reconstruction** estimates the fluid state at cell faces.
- A **flux** quantifies the physical transport across each of those faces.
- A **time integrator** then steps the overall cell state forward in time.
- The **equation of state (EOS)** closes the system by relating thermodynamic quantities like pressure, density, and internal energy.
- **Adaptive mesh refinement (AMR)** dynamically allocates smaller cells only where greater spatial resolution is necessary.
- **Nuclear burning** evolves the fluid's composition and temperature by solving coupled ordinary differential equations (ODEs).
- **Nuclear statistical equilibrium (NSE)** provides an instantaneous equilibrium composition for the active reaction network.

## Contents

1. [Authority and stability](#authority-and-stability)
2. [Capability matrix](#capability-matrix)
3. [Runtime architecture](#runtime-architecture)
4. [Accuracy contract and engineering compromises](#accuracy-contract-and-engineering-compromises)
5. [Build, registration, and command line](#build-registration-and-command-line)
6. [Parameter parsing](#parameter-parsing)
7. [Parameter reference](#parameter-reference)
8. [AMR and plot variable vocabulary](#amr-and-plot-variable-vocabulary)
9. [Stable case API](#stable-case-api)
10. [Source-extension interfaces](#source-extension-interfaces)
11. [HDF5 and restart format](#hdf5-and-restart-format)
12. [Known limitations](#known-limitations)
13. [Source map](#source-map)

## Authority and stability

ARCH exposes two interface levels:

- **Stable case API**: the source surface used by files under
  `simulation/<Case>/`. It consists of `UserInterface.h`, `GlobalDefs.h`, the
  `Setup`/`Init` contract, `SpeciesManager`, and the public `ProblemHelper`
  functions. A case includes exactly those two ARCH headers; concrete EOS,
  dispatch, AMR, and driver headers are not part of this surface.
- **Source-extension API**: template or virtual contracts used to add numerical
  and physical policies inside this repository. Extensions compile against the
  owning headers and are tested together with their callers.

Stability labels in this document mean:

| Label | Meaning |
| --- | --- |
| Stable | The supported interface for writing simulation cases. |
| Source extension | An extension interface compiled and tested with the repository. |
| Internal | Driver/AMR implementation detail outside the case surface. |
| Experimental | Implemented, but validation or interface stabilization is incomplete. |
| Reserved | Parsed or named for future work. |

ARCH builds one executable with internal, functionally split object targets.
Its extension contracts operate at source level.

Scientific provenance is recorded separately from interface stability. The
reaction networks, NSE formulation, and Helmholtz EOS trace to Frank Timmes;
the stellar-conductivity mathematics traces immediately to AMReX-Astro
Microphysics. File-level boundaries and retained terms are listed in
[`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md). Other modules have no
external provenance claim unless their file header or that notice says so.

## Capability matrix

### Execution and mesh

| Feature | Accepted value or interface | Current status | Notes |
| --- | --- | --- | --- |
| Host execution | `compute_backend = cpu` | supported | OpenMP is configured at build time. |
| CUDA execution | `compute_backend = cuda/auto` | supported | Built with `ARCH_ENABLE_CUDA=ON`; explicit CUDA is fail-closed and `auto` may fall back only before construction. |
| Dimension | positive `nblockx1`; zero trailing block counts | supported | `nblockx2=0,nblockx3=0` is 1D; `nblockx3=0` is 2D. |
| Geometry | `cartesian`, `cylindrical`, `spherical` | backend depends on domain | Names are case-insensitive and stored canonically. Both backends share physical cell volumes, face areas, CFL lengths, diffusion spacing and geometric source terms; see the [feature list](Features.md) for scope. |
| AMR | `lrefinemax >= 0` | CPU/CUDA within the [feature scope](Features.md) | Fixed 16-cell block extent per active dimension. Topology/Morton decisions remain on the Host; indicators, conservative migration, ghosts, and reflux execute on the device using shared numerical leaves. |
| Self gravity | `gravity_type = self` | CPU, CUDA | Periodic Cartesian, isolated 3D Cartesian, and tested radial/full-azimuth curvilinear domains; see [self-gravity domains](#self-gravity-domains). |
| Jeans field and refinement | `JENS` | CPU wired; CUDA engineering candidate | Requires self gravity and an explicit backend; see [AMR and plot variable vocabulary](#amr-and-plot-variable-vocabulary) for conditions and validation scope. |

CUDA implements the established Cartesian, radial, spherical polar and three-dimensional cylindrical/spherical hydro routes, registered
flux, reconstruction and time-integrator routes, Ideal/Helmholtz/Tabular3D/Tabular4D
EOS, and RKL1/RKL2 diffusion through the common geometry definitions. Two-dimensional
spherical grids use ARCH's polar `(r,phi)` convention. Runtime
species scratch is sized to the configured composition for passive transport
and AMR; DenseLU has a separate limit of 31 total ODE equations. Dynamic
AMR uses Host topology plans and device numerical indicators/migration, staged
device-store transactions, multiblock exchange, and compact Hydro/RKL reflux.
Restart uses the shared Host checkpoint schema, and output uses the shared
host writer after the required fields have been copied to host memory.

The four built-in burn networks support DenseLU and optional cuDSS solving and
support NSE. Generated packages use the same math on CPU and CUDA when CMake
accepts their [device-math package contract](../src/physics/network/custom/README.md)
and the manifest declares `device_callable_math=true`. Recognized embedded weak
tables have separate read-only storage on each backend. Accepted host-only
packages execute on CPU. cuDSS requires its optional library to be
linked; KLU is CPU-only, and incompatible explicit backend/solver choices are
rejected. External gravity uses
one per-stage source operator on both backends. The
[backend guide](CudaBackendStatus.md) explains execution responsibilities;
the [validation index](../validation/README.md) records numerical checks,
application results and release acceptance.

### Numerical policies

| Category | Runtime values | Status and exact behavior |
| --- | --- | --- |
| Flux | `SW`, `VL`, `Roe`, `HLL`, `HLLC` | dispatched |
| Reconstruction | `pcm`, `donor_cell`; `muscl`, `plm`; `ppm` | dispatched aliases shown; `weno5` appears only in ghost-count code |
| MUSCL limiter | `minmod`, `superbee`, `vanleer`, `mc` | dispatched; unknown values, including `none`, are rejected during configuration resolution |
| Hydro time | `Euler`, `RK1`; `RK2`, `SSPRK2`; `RK3`, `SSPRK3` | Euler, SSPRK2, SSPRK3 |
| Diffusion time | `RKL2`, `RKL1` | RKL2 is second order for the isolated diffusion operator; RKL1 is the optional first-order variant |
| EOS | `ideal`, `tabular`, `helmholtz` | dispatched on CPU and CUDA |
| Gravity | `none`, `external`, `self` | See [self-gravity domains](#self-gravity-domains) for mesh and fluid-face constraints. |
| Network | `aprox13`, `aprox19`, `aprox21`, `iso7`; `custom:<id>` | built-ins plus generated custom packages discovered by CMake |
| Burn ODE | `BE_NR`, `ROS4`, `BD` | all dispatched and covered by the one-zone CPU regression |
| Linear solve | `Auto`, `DenseLU`, `SparseKLU`, `cuDSS` | Case-insensitive; aliases `dense_lu`, `sparse_klu`, and `cu_dss` are accepted. `Auto` selects DenseLU for up to 31 total ODE equations, including temperature and any auxiliary energy states. Larger systems use SparseKLU on CPU or cuDSS on CUDA. SparseKLU is CPU-only, cuDSS is CUDA-only, and incompatible explicit pairs are rejected before backend construction without solver substitution. Missing solver libraries or registered CUDA network code also cause rejection. |

Policy names are ASCII case-insensitive. Accepted aliases are listed above; unknown policies are rejected during configuration resolution.

### Self-gravity domains

External gravity supplies an acceleration. Self gravity solves a composite AMR Poisson field from the current density at each required hydro RK stage. CPU and CUDA use shared mathematics for the following geometries.

| Geometry | Gravity boundary | Fluid faces and mesh conditions |
| --- | --- | --- |
| Cartesian 1D–3D | `periodic` | Every active fluid face is periodic; the Poisson source removes volume-mean density |
| Cartesian 3D | `isolated` | Physical fluid faces may be outflow or reflecting; gravity uses a finite-mass boundary |
| Cylindrical/spherical radial 1D | `isolated` | Nonnegative radius and reflecting inner radial fluid face |
| Spherical equatorial polar 2D `(r,phi)` | `isolated` | Full azimuth with periodic fluid faces; reflecting inner radial face |

| Cylindrical `(r,z,phi)` / spherical `(r,theta,phi)` 3D | `isolated` | Full azimuth; inner radial and tested axis/pole singular faces reflect |
| Qualified scopes of all three geometries, 1D–3D | `dirichlet`, `neumann`, `user` | Per-side potential/outward gradient/linear Robin; paired periodic directions and regular coordinate joins |

Every self-gravity root axis needs a power-of-two cell extent. Root spacing ratios are at most two, and AMR leaves maintain 2:1 balance. `gravity_boundary` must match fluid-face topology. User boundaries combine per-side Dirichlet, Neumann, linear Robin and paired periodic directions on valid annuli, sectors or wedges; coordinate singularities retain regularity joins. See [boundary interfaces and compatibility](guides/UserBoundaries.md). Periodic gravity responds to density relative to its volume mean; isolated gravity uses the full density. The spherical polar 2D potential uses a logarithmic kernel with mass per unit axial length; native cylindrical 2D on CPU/CUDA uses full-ring three-dimensional Newton physics with measures per unit azimuth, physical r/z boundaries and `g_phi=0`. See the [feature list](Features.md#self-gravity-domains) for domain/backend scope and [gravity parameters](#eos-and-gravity) for residual controls.

### Combining methods and physics

The policy tables list available components, not a verified Cartesian product.
Configuration resolves a plan at startup. Switching methods for another run
requires a compatible EOS, material model, domain and build; there is no live
policy-switching interface. Restart also retains the scientific identity checks
listed below. Unknown policy names are rejected during configuration resolution;
inspect the resolved plan and diagnostics before running.

`HLLC + MUSCL/MC + RK2 + RKL2 + BD + self-gravity MG + AMR` runs through the
ordinary shared driver. The [SNIaCoupled example](../simulation/SNIaCoupled/README.md)
checks this combination with Helmholtz, aprox13, DenseLU, thermal conduction and
NSE disabled on CPU/CUDA. Its Cartesian and curved runs establish execution,
field agreement and the recorded gravity checks, not a complete SN Ia model or
convergence of every coupled field. Changing to PPM, RK3, ROS4, another network
or a different transport closure needs the relevant numerical and coupled checks.

| Combination | Current boundary |
| --- | --- |
| Flux + EOS | SW needs a composition-only ideal-gas gamma; Helmholtz and tabular SW are rejected. HLL/HLLC/Roe/VL have general-EOS routes with state-admissibility checks. |
| Diffusion + material | RKL1/RKL2 advance enabled operators. Nonstellar closures use configured constant coefficients. The current Helmholtz stellar branch supplies thermal conductivity only: viscosity and species diffusivity remain zero even if their channel flags are enabled. Explicit constant overrides with Helmholtz diffusion are rejected. |
| Tabular + burning | Equilibrium tables require burning off to avoid double-counting binding energy. Nonequilibrium tables still need appropriate composition axes and weak-process thermodynamics; missing electron `eta` prevents a general aprox19/aprox21 weak-coupling claim. |
| Tabular + thermal diffusion | Automatic stellar conductivity is unavailable; choose a physically appropriate positive `alpha_therm` or disable thermal diffusion. |
| Burn + NSE | The network must supply the declared equilibrium model; generated kinetic networks are not automatically NSE-capable. |
| Burn + backend | DenseLU is limited to 31 total ODE equations; KLU is CPU-only, cuDSS is CUDA-only and optional. Generated CUDA networks need an accepted device-math package. These solvers are separate from the gravity MG solver. |
| Self gravity + domain | See [self-gravity domains](#self-gravity-domains) for the geometry and fluid-face conditions; composite MG runs on tested AMR layouts. |
| Reconstruction/time + AMR | PPM uses MUSCL-MinMod at coarse/fine faces. RK3 does not make the split multiphysics method third order; RKL1 and BE_NR introduce their own accuracy limits. |

A successful capability query or a single-policy device test establishes a
registered route, not coupled physical accuracy. Tabular3D/4D uncommitted
ODE/NSE queries now use local trial-failure status; paired CPU/CUDA checks cover
rejection followed by acceptance while required failures remain fatal. This
qualifies the recovery contract, not arbitrary table/network combinations.
See the [table-EOS contract](../src/physics/eos/TabularEOS.md),
[validation scope](../validation/README.md) and
[table-EOS recovery checks](https://github.com/Shiro-Akane/ARCH/blob/v1.4.0/validation/gravity/flash/O6AcceptanceReport.zh-CN.md).

## Runtime architecture

The executable follows this lifecycle:

```text
main(argc, argv)
  -> RuntimeParams::Load(.par, case_id)
  -> ProblemRegistry::Create(problem name)
  -> case.Setup(config, species)
  -> DispatchSolver
       -> resolve registered execution plan and runtime requirements
       -> probe build/device and query CPU/CUDA capability gates
       -> resolve backend (the only `auto` fallback boundary)
       -> allocate AMRControl/MemoryPool
       -> initialize or restart leaf state
       -> dispatch EOS, burn handle, gravity, time integrator, flux, reconstruction
       -> run_simulation
            -> regrid and IO scheduling
            -> choose hydro/diffusion/burn time restrictions
            -> B(dt/2) D(dt/2) H(dt) D(dt/2) B(dt/2)
            -> advance time
```

The multidimensional hydro RHS accumulates every active-direction face
divergence before an RK stage update. Geometric and gravity sources share the
hydro stage evaluation; self-gravity
prepares a composite field for each required stage and invalidates it after
state or topology changes.

AMR owns topology, block memory, ghost exchange, and flux registers. Hydro and
multi-block diffusion register coarse/fine fluxes and apply reflux after their
respective composite updates.

## Accuracy contract and engineering compromises

Order reporting separates component methods from the coupled calculation.

### Temporal composition

The current driver uses the symmetric composition

```text
B(dt/2) -> D(dt/2) -> H(dt) -> D(dt/2) -> B(dt/2)
```

where `B`, `D`, and `H` denote burning, diffusion, and hydro including gravity
and geometric sources. The composition gives:

- symmetric Strang composition limits the coupled problem to at most second
  order, even when the hydro substep uses SSPRK3;
- the default RKL2 substep is second order for isolated diffusion; the complete
  split method remains at most second order (optional RKL1 is first order);
- the adaptive stiff burn solver and any NSE projection must be verified
  separately before a second-order coupled convergence claim is made;
- regridding events, solution-dependent limiters, shocks, and safeguard activation
  can prevent the asymptotic order from appearing.

### Spatial reconstruction and AMR

- PCM is nominally first order.
- MUSCL/PLM is nominally second order in smooth regions before limiter activation.
- PPM provides nominally third-order reconstruction; coupled temporal order
  follows the Strang composition.
- In the uniform-grid smooth-advection baseline, PPM's final-pair L1 rate is
  3.993 and passes the 2.7 acceptance threshold. This smooth-contact result is
  not a general fourth-order claim.
- At a 2:1 coarse/fine interface, ARCH uses second-order MUSCL-MinMod from
  `AMRInterfaceReconstruction.h` for the face reconstruction.
- Shock convergence uses norms and shock-problem rates; discontinuities reduce
  local order.

### Low-density states and repair accounting

A positive, thermally resolvable density below `sml_rho` is bounded while preserving velocity and composition. `min_eint` bounds positive, resolvable specific internal energy; a state above `max_eint` fails. Zero/negative density, nonfinite values, unresolved thermal energy and invalid composition also fail. For a low-density study, set `sml_rho` below the density range the solution is intended to resolve.

Accepted repairs accumulate changes to conserved quantities with physical cell volumes and final RK weights. The changes appear in `state_repairs.txt` and checkpoints. Numerical leaves still use the actual positive density for forces, CFL and fluxes. Reconstruction and shared face fluxes use conservative limiting, followed by state checks after AMR reflux. Pressure admissibility follows the selected EOS. See [low-density validation](../validation/low_density/README.md) for analytic and near-vacuum cases.

### Build reproducibility and compile-time compromise

Application and CPU dispatch targets use the toolchain's Release settings or the
caller's `CMAKE_CXX_FLAGS_RELEASE`. CUDA translation units use `CMAKE_CUDA_FLAGS_RELEASE`.
The floating-point contract uses `-fno-fast-math -fno-math-errno -ffp-contract=off`
on GNU/Clang, `/fp:strict` on MSVC, and
`--fmad=false --ftz=false --prec-div=true --prec-sqrt=true` on NVIDIA CUDA.
Compilation and linking preserve compensated sums and ordered evaluation.
Cross-machine bitwise reproducibility is not assumed: [validation records](../validation/README.md)
identify the compiler, flags, thread count, hardware and accepted numerical tolerances.
Release LTO/IPO is enabled when supported by the toolchain.
`-fno-math-errno` removes unused mathematical-library errno side effects;
ARCH checks domains and finite results explicitly. It does not enable algebraic
reassociation, finite-only assumptions or flushing subnormal values to zero.
Bound compiler memory with build-job limits rather than lower runtime optimization. Burner policies are type-erased behind
`BurnerHandle` before the full flux matrix, limiting repeated network/ODE
instantiation across hydro routes. CUDA splits follow the same functional
boundaries, with separate backend compile pools.

## Build, registration, and command line

### Build contract

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DARCH_ENABLE_OPENMP=ON
cmake --build build --parallel 1
```

CMake fetches HighFive during configuration and links HDF5 C++/HL libraries.
KLU is enabled by default: CMake first looks for an installed KLU package and,
if absent, fetches pinned SuiteSparse v7.13.0 and builds only KLU, BTF, AMD,
COLAMD, and SuiteSparse_config. EOS `.dat`/`.h5` assets may require Git LFS.

CUDA sparse burning additionally uses optional cuDSS discovery with
`ARCH_ENABLE_CUDSS=ON` (default) and `CUDSS_ROOT` for an installed prefix; a
user-local installation is supported. The ARCH adapter requires the reviewed 0.8
API and a matching runtime version. A network/EOS combination becomes available
after its registered execution code and library are linked. Missing cuDSS does
not prevent a dense-only CUDA build, but sparse requests are rejected. See the
[build guide](guides/Build.md#parallel-compilation-and-memory) for executable output and
`tools/run_memory_guarded.py`. Start with `--parallel 1` when available memory
is uncertain, then choose the heavy-pool and total-job limits from measurements.
The guard allows bounded swap growth and stops sustained memory or I/O stalls.
Simulation capacity is measured separately for the selected workload.

`ARCH_CUDSS_IR_STEPS` is a nonnegative integer CMake setting (default `2`)
for cuDSS's device-side iterative-refinement passes. `0` disables them for
diagnostics. It changes only the linear-solver adapter, not the ODE tolerances or
the Auto cutoff: at most 31 total equations use DenseLU. Thirty isotopes plus
temperature and a weak-energy integral already form a 32-equation system.
The adapter keeps cuDSS `IR_TOL=0` and checks the residual of the original matrix
component by component after the solve. ARCH accepts a correction only when this
accuracy check passes, not simply when the library reports success.
This setting affects only compilation of the host-side adapter and does not
reinstantiate CUDA network/EOS kernels.
See the [cuDSS refinement contract](https://docs.nvidia.com/cuda/cudss/types.html#cudssconfigparam-t).

Relevant cache controls are `ARCH_ENABLE_KLU` (default `ON`),
`ARCH_FETCH_SUITESPARSE` (default `ON`), `ARCH_CUSTOM_NETWORK_ROOT` (the
generated-package root), and `ARCH_CUSTOM_NETWORKS` (an optional semicolon list
of custom IDs to compile). `BUILD_TESTING=ON` registers the maintained
ideal-gas tabular EOS and 161-equation KLU regressions. Restart, AMR, real-table,
and generated-network audit evidence is retained together under `validation/`
without adding per-audit test targets.

Sources are found with CMake `GLOB_RECURSE` over `src/core`, `src/physics`,
`src/numerics`, `src/io`, and `simulation`, excluding the generated custom
network subtree handled by its registry. The glob uses `CONFIGURE_DEPENDS`, so
the build regenerates when a `.cpp` is added; an explicit CMake configure is
also valid.

### Case registration

The maintained registration macro is:

```cpp
REGISTER_PROBLEM_CLASS("RuntimeName", CaseClass);
```

It registers a factory during static initialization. Duplicate names overwrite
the existing entry. The case class must be default
constructible. To register a pair of free functions, use:

```cpp
REGISTER_PROBLEM("RuntimeName", setup_function, init_function);
```

### Command line

```text
./bin/ARCH <ProblemType> <ParFile>
```

Ordinary simulations use these two positional arguments. `ARCH --config-schema` emits the standard configuration catalogue. `ARCH --inspect-config <ProblemType> --config-stdin` reads unsaved parameter text from standard input and returns parsed values, provenance and diagnostics. Inspection runs before case Setup and backend construction, so actual initialization and execution determine whether a case can run. See the [configuration inspection API](../src/api/docs/CONFIGURATION_API.md) for the protocol.

## Parameter parsing

`ConfigParser` reads the first `=` on each non-empty line, removes text after
`#`, trims whitespace, and records raw tokens and locations. Duplicate keys are rejected with their
locations; no occurrence is selected. Keys are case-sensitive. Non-comment lines
without an equals sign and empty keys are rejected.

Important behavior:

- standard integer and floating-point values require complete numeric tokens; floating-point values accept decimal or scientific notation;
- Boolean values accept only `true` or `false`, case-insensitively; numeric
  `0`/`1` and `on`/`off` are rejected;
- geometry, boundary, gravity, and compute-backend tokens are normalized to
  ASCII lowercase once during parameter loading;
- unknown keys are rejected after standard, case and composition ownership is resolved;
- case parameters must be declared before Setup. `SimConfig::Get<T>` reads resolved
  declared values; its second argument does not fill missing input. Invalid values
  preserve their raw token but do not acquire a valid resolved value or source;
- grid bounds `x1/x2/x3_min/max` and external gravity fields `gravity_g_x/y/z` use a restricted expression parser: lowercase `pi`, `-pi`,
  `2*pi`, `pi*2`, `pi/2`, and `exp(number)` such as `exp(1)`. Results must be
  finite. Standalone `e/E`, `sin`, `cos`, and `log` are outside `.par` syntax;
  `e/E` in `1e8` or `1E8` is only a scientific-notation exponent marker;
- paths are interpreted relative to the process working directory. Write ordinary
  paths without surrounding quotes: `out_dir = output/my run` retains the internal
  space. `#` starts a comment even inside quotes;
- EOS dispatch removes single and double quote characters from `eos_table_path`
  and `eos_helm_table_path`; other strings retain parser text, including quotes.

Invalid selections are handled as follows:

| Invalid choice | Current behavior |
| --- | --- |
| flux | error during configuration resolution; no fallback |
| reconstruction | error during configuration resolution; no fallback |
| MUSCL limiter | error during configuration resolution; no fallback |
| hydro integrator | error during configuration resolution; no fallback |
| gravity | exception during configuration resolution |
| EOS, network, ODE, linear solver | exception |
| diffusion integrator | exception during configuration resolution |

Inspect configuration diagnostics before startup. Legal aliases and explicit auto policies retain their documented semantics; unknown methods do not silently select another method. `gravity_G` is retired; production gravity uses the shared CGS constant, with a read-only checkpoint identity.

### Migrating input files

Current inputs use `time_integrator` for hydro stepping. The former standard keys `timeintegrator`, `enforce_mass_conservation`, `burn_verbose_level`, `ode_use_numerical_jac` and `ode_freeze_jacobian` produce a `RETIRED_PARAMETER` diagnostic. Remove them from older case files and choose the intended physical and numerical settings from the current tables below.

Normalized tabular EOS data require an explicit free-energy potential, physical component declarations and nuclear-equilibrium metadata. Native EOSDriver total tables and supported original baryon tables retain their own contracts. Earlier normalized direct tables should be prepared to the current [table data contract](../src/physics/eos/TabularEOS.md). Checkpoints resume only with matching scientific identity; use the originating executable for an earlier trajectory or initialize a new current case.

## Parameter reference

Configuration extension 3 preserves missing input separately from zero/false. Only entries marked Default below have an approved missing-value default; required and conditional inputs have none. A conditional input is required only when its Core-declared consumer is active. Unknown dependencies remain unresolved. Storage initialization and template recommendations do not supply missing inputs. The runtime binary schema and [configuration contract](development/ConfigurationContractPlan.zh-CN.md) define the full conditions.

### Grid and geometry

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `geometry` | string | Required | `cartesian`, `cylindrical`, `spherical` |
| `nblockx1` | int | Required | positive root blocks |
| `nblockx2` | int | Required | `0` removes axis 2 |
| `nblockx3` | int | Required | `0` removes axis 3; axis 3 requires active axis 2 |
| `max_blocks` | int | Default: `2000` | strict AMR memory-pool capacity |
| `x1_min/max` | expression | Required: active x1 | active axis must have max > min |
| `x2_min/max` | expression | Required: active x2 | angular restrictions depend on geometry/dimension |
| `x3_min/max` | expression | Required: active x3 | angular restrictions depend on geometry/dimension |
| `x1l_boundary_type` | string | Required: active x1 | `outflow`, `reflect`, `periodic`, `neumann`, `user`; fluid `inflow/dirichlet` alias prescribed state; see [user boundaries](guides/UserBoundaries.md) |
| `x1r_boundary_type` | string | Required: active x1 | same |
| `x2l_boundary_type` | string | Required: active x2 | same |
| `x2r_boundary_type` | string | Required: active x2 | same |
| `x3l_boundary_type` | string | Required: active x3 | same |
| `x3r_boundary_type` | string | Required: active x3 | same |

Logical coordinate meanings are:

| Geometry | 1D | 2D | 3D |
| --- | --- | --- | --- |
| Cartesian | x | x, y | x, y, z |
| Spherical | r | r, phi | r, theta, phi |
| Cylindrical | r | r, z (CPU) | r, z, phi |

Converted `PointCoords` use the fixed origin `(0,0,0)`. The logical axes in the table determine the physical Cartesian and native coordinate fields; unsupported geometry/dimension combinations reject before conversion.

Every `bool` parameter accepts `true` or `false` case-insensitively (for example,
`TRUE`, `False`, and `tRuE`). Numeric `0/1`, `on/off`, `yes/no`, partial matches,
and any other spelling are rejected with the parameter name in the error.

### Switching fluid models

[ModelSwitch.par](../simulation/BurnGradient/ModelSwitch.par) is a complete, dual-use input for a [BOTH build](guides/Build.md#hydrodynamics-and-staged-compilation). From the source root, run `build/linux-core/bin/ARCH BurnGradient simulation/BurnGradient/ModelSwitch.par`. Save the first output directory separately before the second run. Edit only `hydro_model = newtonian` to `hydro_model = srhd` and start again from the initial state. The input keeps Helmholtz, aprox13, BE_NR, DenseLU, thermal conduction and ENUC refinement enabled. The relaxation time in the example is a test value. Choose a physical proper relaxation time for the material in a scientific run.

SRHD here covers one process on CPU or CUDA, 1D Cartesian geometry, HLL with Davis speeds and RK2. Use `SrWave` for an ideal gas or `BurnOneZone` and `BurnGradient` for the stellar mixture. Thermal transport requires longitudinal motion. Its signal speeds and stability are checked using the actual local state. Avoid self-gravity, external gravity, NSE, shock suppression, viscosity and species diffusion for these SRHD cases. Existing Newtonian inputs keep their solver choices. `compute_backend = auto` prefers a compatible CUDA path and reports the reason when selecting CPU. Set `compute_backend = cpu` for a small run or `cuda` to require a usable device. A missing solver, incompatible combination or unavailable device stops an explicit CUDA request before output. A fresh process may resume this model on the other supported backend.

### Hydro numerics and execution

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `hydro_model` | string | Defaults to `newtonian` | Selects the fluid equations. Use a build containing `srhd` for the SrWave example. Run `--check-run` to check the combination. Restart files are model-specific. |
| `solver` | string | Required | `SW`, `VL`, `Roe`, `HLL`, `HLLC` |
| `hll_wave_speed` | string | Required: HLL/HLLC | HLL/HLLC Roe–Glaister or `davis` endpoint signal speeds; other fluxes reject a nondefault choice |
| `reconstruct` | string | Required | `pcm`, `donor_cell`, `muscl`, `plm`, `ppm` |
| `limiter` | string | Required: selected reconstruction consumes a limiter | MUSCL only: `minmod`, `superbee`, `vanleer`, `mc` |
| `time_integrator` | string | Required | `Euler/RK1`, `RK2/SSPRK2`, `RK3/SSPRK3` |
| `cfl` | double | Required | explicit hydro CFL; finite and `0 < cfl <= 1`, checked at load time |
| `EntropyFix` | bool | Required: selected flux consumes entropy fix | enables entropy-fix smoothing |
| `EntropyFixCoefficient` | double | Default: `0.1` | used when entropy fix is enabled |
| `sml_rho` | double | Required | positive, resolvable density repair floor; set with the intended low-density solution in mind |
| `min_eint` | double | Required | positive, resolvable specific internal-energy repair floor |
| `max_eint` | double | Required | rejection ceiling for specific internal energy, without clipping |
| `compute_backend` | string | Required | `cpu`, `cuda`, or `auto`; explicit CUDA is fail-closed and `auto` may fall back only before construction |
| `cuda_device` | int | Default: `0` | CUDA runtime device ordinal used by probing, construction, and lifecycle operations |

All fluxes use the full physical face EOS; approximate face thermodynamics is
not a supported runtime option.
`hll_wave_speed=davis` applies to both HLL and HLLC independently of the
PCM/MUSCL/PPM reconstruction choice; it changes signal estimates, not the EOS.
`eos_coulomb_mult` scales Helm Coulomb pressure, energy and derivatives together
and retains the original nonpositive pressure/energy guard. It does not change
tabular component discovery or electron completion.

### AMR

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `lrefinemin` | int | Required | stored; current hierarchy behavior should be verified before relying on a nonzero minimum |
| `lrefinemax` | int | Required | maximum refinement level; zero disables refinement |
| `regrid_interval` | int | Required: dynamic AMR | must be positive |
| `refine_var` | string list | Required: dynamic AMR | comma or `+`; canonical fields or registered species |
| `jeans_cells` | double | Required: `refine_var` contains `JENS` | finite and `>=4`; minimum number of physical grid spacings required to resolve each cell's Jeans length |
| `refine_threshold` | double | Required: active curvature AMR indicator | Lohner indicator, `[0,1]` |
| `derefine_threshold` | double | Required: active curvature AMR indicator | must be `>=0` and less than refine threshold |

`refine_var` is validated even when `lrefinemax = 0`.

### EOS and gravity

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `eos_type` | string | Required | `ideal`, `tabular`, `helmholtz` |
| `eos_table_path` | string | Required: selected EOS requires a table | required for tabular/Helmholtz |
| `eos_helm_table_path` | string | Default: empty | auxiliary electron table for missing-component completion; empty uses the existing Timmes table |
| `eos_coulomb_mult` | double | Required: Helmholtz | Helmholtz ion Coulomb correction fraction, finite `[0,1]`; nondefault values require Helmholtz; independent of electron completion |
| `gamma` | double | Required: IdealGas | ideal-gas model gamma |
| `gravity_type` | string | Required | `none`, `external`, `self`; see the [feature list](Features.md#self-gravity-domains) for self-gravity domains and backends |
| `gravity_g_x/y/z` | expression | Required: external gravity; all components | Native orthonormal momentum slots; cylindrical `(r,z,phi)`, including 2D. No Cartesian projection |
| `gravity_G` | expression | Retired; rejected | Reports RETIRED_PARAMETER; no input override |
| `gravity_boundary` | string | Required: self gravity | `periodic`: remove volume-mean density; `isolated`: existing finite-mass/radial/logarithmic closure; `dirichlet`: zero potential; `neumann`: zero outward gradient with Gauss compatibility; `user`: per-side data from `gravity_boundary.cpp` |
| `gravity_rtol` | float | Required: self gravity | Positive relative volume RMS residual target, smaller than one |
| `gravity_atol` | float | Required: self gravity | Nonnegative absolute residual in `s^-2`; zero keeps relative accuracy |
| `gravity_max_cycles` | int | Default: `200` | Positive outer MG/FGMRES iteration limit; failure stops evolution |

For `eos_type=tabular`, EOSDispatcher recognizes normalized HDF5 with rank 3 or
4, EOSDriver total-EOS HDF5, and the original positive-temperature 16-column
baryon ASCII main tables used by Shen EOS2/EOS4. Selection uses file content,
not an EOS-name list. The [source and HDF5 contract](../src/physics/eos/TabularEOS.md)
defines the layouts, units, derivative constraints and supported domains;
arbitrary CompOSE or unrelated ASCII layouts remain unsupported.

Normalized `eos_components` declares `baryons`, `baryons,electrons_positrons`,
`baryons,photons`, or `baryons,electrons_positrons,photons` (`total` is an alias
for the last). The host loader adds only missing electron/positron or photon
terms to a `free_energy` potential; it does not modify source files, duplicate
ions/Coulomb terms, or add separate pressure/energy fields. Schema 2 requires component and nuclear-equilibrium declarations; missing metadata are rejected. Complete tables and
photon-only completion do not load the auxiliary electron table. If electrons
are missing, an empty `eos_helm_table_path` resolves to
`EOS_toolkit/tables/helmholtz/helm_table.dat`.

Optional positive finite `baryon_mass_g` specifies the fixed `rho=m_B*n_B`
convention; electron density and specific-energy units are converted together,
without changing physical pressure. Rank 3 requires a physical `Ye` coordinate
for electron completion; rank 4 uses `Zbar/Abar`. Optional
`free_energy_dlnrho`/`free_energy_dlnT` supply source potential constraints
`P/rho` and `-T*S`. The original baryon reader uses source F/P/S, its fixed mass
and documented constant E/F reference difference; it does not fit energy zeros.
Printed source E remains an independent consistency diagnostic, and the source
F/E/S residuals are not universally within half a printed unit.

All free-energy tables use the same
strict masked-domain and temperature-inversion policy whether supplied total
or completed automatically. One load-time constant energy reference may be
needed; there are no per-state shifts. Invalid source/component derivative
stencils, out-of-domain queries and absent or multiple valid thermal roots are
rejected. The source/interpretation fingerprint includes any electron supplement
actually used. EOSDriver total tables retain their native axes and encoded
pressure/energy interpolants, with their own strict validity and inverse checks.

Native nuclear-equilibrium tables, or normalized integer
`nuclear_equilibrium=1`, require `use_burn=false` to avoid double-counting nuclear
binding. All table routes also reject Steger-Warming flux splitting and
automatic stellar conductivity; use a general-EOS flux and explicit constant
thermal diffusivity, or disable it. An allowed kinetic energy source does not
establish compatibility with every weak network: tabular views do not provide
a physical electron `eta`, needed by the `aprox19`/`aprox21` electron-capture
terms. Their existing Helmholtz routes are unchanged. No generic weak-process
compatibility is implied by the component-completion interface.

The original `EOS_toolkit/tables/baryon/eos2.tab` and `eos4.tab` assets are
unmodified, LFS-managed author data under the identified CC BY 4.0 deposit.
Processed HShen HDF5 is investigated for compatibility but not bundled.
Format compatibility and sampled tests do not qualify an arbitrary table or
its full domain; see the [EOS validation record](../validation/README.md#equation-of-state)
and [table provenance](../THIRD_PARTY_NOTICES.md#external-shen-eos-tables-and-eosdriver-compatible-formats).

The maintained Helmholtz validation asset is the `helm_table.dat` member of the
`helmholtz.tar.xz` archive downloaded from the
[Timmes EOS page](https://cococubed.com/code_pages/eos.shtml). It is downloaded
to `EOS_toolkit/tables/helmholtz/helm_table.dat` through Git LFS and has
size 60,242,514 bytes and
SHA-256
`c9a57c26c6fd2b2b378b9d5295ca1214022f6fec6289d038b47bf8c8938881a1`.
The original table member is the validation authority. The loader uses the
fixed 541×201 Timmes layout and requires all four data blocks; the burn baseline
also requires the exact checksum above.

Helmholtz retains the source Coulomb positivity safeguard. Near cold, strongly
coupled states its cutoff can make energy inversion non-unique; a small residual
does not establish a unique temperature or qualify that material regime. The
protected fixed-seed inverse is retained. This is separate from normalized
free-energy table inversion, which explicitly rejects multiple valid roots.

### Burning, network, and ODE

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `use_burn` | bool | Required | enables the burn module |
| `network_name` | string | Required: case/EOS/burn consumes a network | built-ins above or any compiled `custom:<id>`; NSE availability follows package metadata |
| `nuclearTempMin` | double | Required: burn enabled | K; burn activation threshold |
| `nuclearDensMin` | double | Required: burn enabled | g/cm3; burn activation threshold |
| `smallt` | double | Required: temperature floor consumed | K; burn state floor |
| `smallx` | double | Required: composition floor consumed | composition floor |
| `enucDtFactor` | double | Required: burn enabled | energy-release time-step limiter; an explicitly huge value is effectively off |
| `burn_macro_rollback` | bool | Default: `false` | rolls back and retries the full split macro step with a shrunken `dt` when accepted burn energy release exceeds `enucDtFactor` |
| `use_shock_burn_limiter` | bool | Default: `false` | suppresses nuclear burning inside compressive numerical shock transition zones (`div(v) < 0` and relative pressure jump `> 1/3`) |
| `use_nse` | bool or `auto` | Required: burn enabled | `true` requires NSE support; `false` disables it; `auto` enables it only for a capable network |
| `nseTempThreshold` | double | Required: NSE true/auto enables it | finite positive K; the same strict `T > threshold` for true and auto |
| `nseDensThreshold` | double | Required: NSE true/auto enables it | finite nonnegative g/cm3; the same strict `rho > threshold` for true and auto |
| `ode_solver` | string | Required: burn enabled | `BE_NR`, `ROS4`, or `BD` |
| `linear_solver` | string | Default: `Auto` | Case-insensitive `Auto`, `DenseLU`, `SparseKLU`, or `cuDSS` (`dense_lu`, `sparse_klu`, `cu_dss` aliases accepted); see backend-dependent selection below |
| `ode_rtol` | double | Required: burn enabled | relative ODE tolerance |
| `ode_atol` | double | Required: burn enabled | absolute ODE tolerance |
| `ode_max_newton_iter` | int | Default: `50` | Newton limit where used |
| `ode_max_substeps` | int | Default: `10000` | adaptive substep limit |
| `ode_dt_safe_fac` | double | Default: `0.9` | adaptive controller safety factor |
| `ode_dt_fac_max` | double | Default: `2.0` | growth factor |
| `ode_dt_fac_min` | double | Default: `0.1` | shrink factor |
| `ode_initial_dt_frac` | double | Default: `1` | fraction for the first internal trial; adaptive rejection still applies |
| `dt_init` | double | Required: burn enabled | first macro step when burn is enabled |
| `dt_min` | double | Default: `1e-20` | abort threshold for macro step |
| `dt_max` | double | Default: `-1` | macro-step cap in s; `-1` disables this extra cap, otherwise finite and at least `dt_min`; never relaxes CFL/burn limits |
| `tstep_change_factor` | double | Default: `1.2` | maximum macro-step growth after first step |

`ROS4` uses a matched four-stage, fourth-order, L-stable tableau. Each internal
step evaluates one Jacobian, factors `I - gamma*dt*J` once, and reuses the
factors for all stages. Its aprox13/Helmholtz one-zone result passes the current
BE_NR cross-solver tolerance. Production studies still report a
substep/tolerance convergence series and compare species and energy histories,
especially when extending the network or EOS coupling.

The current correctness revision separates BE_NR's nonlinear convergence from
time accuracy: the Newton correction must fit one tenth of the ODE error scale,
then a backward-Euler/trapezoidal endpoint difference estimates the second-order
local error. The accepted solution remains first-order backward Euler. Tightening
`ode_rtol`/`ode_atol` now controls that local estimate, not merely the linear/Newton
solve; it is not a promised global relative-error bound. All three ODEs share
the fixed-density first-law RHS and Jacobian assembly, including composition-
dependent EOS energy and heat-capacity derivatives. The equations and energy
handoff are described in the [network technical note](physics/TimmesNetworks.md#4-temperature-equation-jacobian-and-lhs-conventions).
Independent time/energy checks are recorded in [burn validation](../validation/README.md#burning-and-networks).

The last three are registered standard time-step controls.
Network-specific initial fractions such as `xc12` are consumed by the selected
network setup implementation.

### Diffusion

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `use_diffusion` | bool | Required | enables the diffusion module |
| `diff_integrator` | string | Required when diffusion is enabled | Retain `RKL1` or `RKL2` for Newtonian runs. SRHD resolves heat transport to coupled `sr_heat_rk2`, a read-only plan value. |
| `sr_heat_relaxation_time` | double | Required for SRHD thermal conduction | Positive proper time in seconds. No default. Dormant for Newtonian runs. |
| `diff_cfl` | double | Required: diffusion enabled | RKL step control or the SRHD bound including thermal signal speed and relaxation |
| `diff_max_stages` | int | Default: `256` | caps the Newtonian STS polynomial and macro step |
| `use_thermal_diff` | bool | Required: diffusion enabled | thermal conduction |
| `use_viscous_diff` | bool | Required: diffusion enabled | momentum diffusion |
| `use_species_diff` | bool | Required: diffusion enabled | composition diffusion |
| `nu_visc` | double | Required: constant viscous transport required | constant non-Helm kinematic viscosity |
| `alpha_therm` | double | Required: constant thermal transport required | constant non-Helm thermal diffusivity |
| `D_spec` | double | Required: constant species transport required | constant non-Helm species diffusivity |

With Helmholtz diffusion, omit all three constant override keys to select
`diffusionCoe` transport. Presence of an override key is rejected, including a
zero value. This material closure currently supplies thermal conduction only;
viscous/species flags do not create nonzero coefficients.

### Time, output, and restart

| Key | Type | Missing-input policy | Contract |
| --- | --- | --- | --- |
| `tmax` | double | Required: evolution; initial-only requests may omit | target physical time |
| `max_steps` | int | Default: `-1` | positive value enables step stop |
| `out_dir` | string | Default: `data` | created before logging |
| `base_name` | string | Default: `arch` | output filename prefix |
| `plt_dt` | double | Default: `-1` | positive physical-time interval |
| `plt_dstep` | int | Default: `-1` | positive step interval |
| `chk_dt` | double | Default: `-1` | positive physical-time interval |
| `chk_dstep` | int | Default: `-1` | positive step interval |
| `plt_variables` | string list | Default: `ALL` | comma or `+`, canonical fields/species |
| `restart` | bool | Default: `false` | enables checkpoint restart |
| `restart_file` | string | Required: restart=true | must be non-empty when `restart = true` |

At step zero, ARCH writes an initial PLT and CHK. After advancing at least one
step, reaching either target time or `max_steps` forces final output. An already
finished restart does not duplicate those files.

The console column `dt_burn` reports the executed burn half-step (`dt/2`), not
the next-step burn limiter. Use checkpoint timestep-controller state when
checking an active ENUC limit. In `run_timings.tsv`, `driver_seconds` includes
`output_seconds` as well as driver setup and stepping; subtracting output does
not produce a pure hydro-kernel timer.

## AMR and plot variable vocabulary

Canonical names are case-insensitive after tokenization. Rejected short aliases
include `rho`, `p`, `u`, `v`, `w`, and `eng`.

| Name | Meaning | AMR | PLT | Availability |
| --- | --- | --- | --- | --- |
| `DENS` | mass density | yes | yes | all models |
| `PRES` | pressure from active EOS | yes | yes | all EOS |
| `TEMP` | temperature from active EOS | yes | yes | all EOS |
| `VELX/Y/Z` | physical velocity components in the selected computational chart | yes | yes | Output selects active dimensions; physical component meaning follows the chart |
| `ENER` | total energy density | yes | yes | all models |
| `VORT` | metric-aware curl magnitude | yes | yes | implemented geometries |
| `DIVV` | metric-aware velocity divergence | yes | yes | implemented geometries |
| `ENTR` | local `p/rho^Gamma1` proxy | yes | yes | finite positive EOS state |
| `ENUC` | signed nuclear specific-energy source rate | yes | yes | burning enabled |
| `JENS` | Jeans length divided by the largest active physical grid spacing | yes | yes | self gravity; explicit CPU, or explicit Cartesian CUDA engineering candidate |
| `SPECIES` | every registered species | yes | yes | registered composition |
| registered name | one species/tracer | yes | yes | case-insensitive lookup |

`CONSERVED` selects `DENS`, active velocities, and `ENER`. `ALL` selects every
available PLT field and registered species.

Selecting `JENS` for refinement or explicit output requires `gravity_type=self`
and an explicit `compute_backend=cpu`, or `compute_backend=cuda` with
`geometry=cartesian`. `auto` and curved-coordinate CUDA combinations are
rejected. Refinement also requires a finite `jeans_cells >= 4`; selecting only
the output field does not require that refinement parameter.
`plt_variables=ALL` includes `JENS` for the self-gravity/backend combinations
above. The canonical name is `JENS`; aliases such as `JEANS` and inputs that
fail these conditions produce errors rather than disabling the indicator.
Meeting the configuration conditions does not establish backend readiness:
explicit CUDA still requires an available CUDA build and device.

The configuration requirements for `JENS` are listed above; see the [feature list](Features.md#self-gravity-domains) for tested models and backends.

`ENTR` is the local proxy `p/rho^Gamma1`, with
`Gamma1 = rho*c_s^2/p` from the active EOS. It is the usual constant-gamma
ideal-gas invariant and a refinement proxy for general EOS policies.
It is not an absolute entropy returned by the EOS and must not be used to move
a general state along an isentrope. Fixed-composition isentropic state
construction uses the differential EOS identity documented under the EOS
policy interface.

## Stable case API

### Include surface and class contract

For `simulation/<Case>/<Case>.cpp`:

```cpp
#include <UserInterface.h>
#include <GlobalDefs.h>
```

These are the only ARCH headers a case may include. C++ standard-library
headers remain unrestricted. EOS operations exposed to a case go through
`ProblemHelper`, so selecting a different runtime EOS never changes case
includes or introduces a concrete EOS policy type.

The relative path assumes the maintained two-level case layout. A case class is
wrapped by `TypedProblemGenerator<T>` and must be default constructible:

```cpp
void Setup(SimConfig &config, SpeciesManager &specs);
void Init(const PointCoords &point, PrimitiveData &out) const;
```

`Setup` runs once before allocation. `Init` populates the allocated root blocks,
including ghost storage, through an OpenMP loop. Initial and later fine blocks
are created by conservative AMR transfer; `Init` is not called again to
overwrite them. Keep it deterministic and thread-safe.

### `SimConfig`

```cpp
template <typename T>
T SimConfig::Get(const std::string &key, T default_value) const;

double SimConfig::GetCustomParam(
    const std::string &key, double default_value) const;
```

`T` is practically a numeric type convertible from stored `double`, or
`std::string`. Core values already copied into `grid`, `numerics`, `execution`,
`physics`, `amr`, and `io` should be read from those typed structures.

### `SpeciesManager`

Maintained case-facing operations are:

```cpp
int add_species(std::string name, arch::config::MaterialValue A,
                arch::config::MaterialValue Z, arch::config::MaterialValue gamma,
                arch::config::MaterialValue Cv);
int add_species(std::string name, double A, double Z, double gamma, double Cv);
int GetSpeciesID(const std::string &name) const;
int count() const;
std::string get_name(int id) const;
double get_A(int id) const;
double get_Z(int id) const;
double get_gamma_ref(int id) const;
double get_Cv_ref(int id) const;
```

Application Setup registers provenance-bearing values using
config.MaterialConstant(value, fieldOwner) for model definitions and
config.MaterialInput(key) for resolved numeric inputs. The raw-double overload
remains available for isolated mathematical species views, but its records do
not pass application preparation provenance checks. No species are invented for
cases that legitimately do not register them.


IDs are registration-order indices. `GetSpeciesID` is case-insensitive and
returns `-1` when absent. Property getters use unchecked IDs.

### `PointCoords`

```cpp
struct PointCoords {
    double x, y, z;
    double r, theta, phi;
    double r_cy, phi_cy, z_cy;
};
```

Spherical 2D uses the polar `(r,phi)` plane. Cylindrical 2D uses `(r,z)` on CPU and CUDA, retaining physical momenta `(rho*u_r,rho*u_z,rho*u_phi)` and the `cylindrical-rz-pwc` artifact identity. Geometry and optional gravity use separate owners. Method/EOS combinations and scientific endpoints require their own [validation](../validation/README.md); radial 1D and full 3D retain their established routes.

`Grid::GetPhysicalCoords` populates every representation. For a 3D spherical
density profile centered at the origin, let `rho_bg > 0`, `rho_peak > 0`, and
`width > 0` be case parameters in CGS units. Inside `Init`, the Cartesian form is:

```cpp
const double r2 = point.x * point.x + point.y * point.y + point.z * point.z;
out.rho = rho_bg + rho_peak / (1.0 + r2 / (width * width));
```

The same profile in spherical coordinates is:

```cpp
const double r2 = point.r * point.r;
out.rho = rho_bg + rho_peak / (1.0 + r2 / (width * width));
```

These are alternative density assignments that give the same initial field at
a physical position up to floating-point rounding. `point.r` and `point.x/y/z`
are always available and can be used together in one case. Settings such as
`geometry=cartesian` select the computational grid and its metric; they do not
restrict which coordinate fields `Init` reads. A Cartesian grid provides
`point.r`, while a spherical grid provides `point.x/y/z`. Changing grid geometry
changes the discretization.

When describing a physical field in curved coordinates, distinguish the field
center from the global coordinate origin. For a 2D Cartesian domain restricted
to positive coordinates, place a circular profile at the lower-left boundary.
Declare `double center_x_ = 0.0, center_y_ = 0.0;` in the case class, then
read the existing grid bounds directly in `Setup`:

```cpp
center_x_ = config.grid.x1_min;
center_y_ = config.grid.x2_min;
```

`Setup` writes these members, and `Init` on the same object reads them;
`Init` has no `config` parameter. In `Init`, use $r_{\mathrm{local}}^2=(x-x_c)^2+(y-y_c)^2$, where `x/y` are
`point.x/y` and `x_c/y_c` are the saved center coordinates. `point.r` still
measures from the global `(0,0,0)` origin. Shifting the physical profile does
not shift the origin or axis of the curved grid metric; on a curved grid,
`x1_min` is a native radial bound. See the [case guide](guides/SimulationCase.md#pointcoords)
for a complete example. The second logical coordinate is planar azimuth `phi` in spherical 2D and axial length `z` in native cylindrical 2D.

### `PrimitiveData`

```cpp
struct PrimitiveData {
    double rho, u, v, w, p;
    double temperature;
    bool has_temperature;
    std::vector<double> mass_fractions;
    void SetMassFraction(int id, double value);
    void SetTemperature(double value);
};
```

The framework resets the values before each `Init` call and pre-sizes the
composition vector to the registered species count. `SetMassFraction` can resize
for a larger ID and requires `id >= 0`. Conservative momenta and energy are
derived after `Init` through the selected EOS. `SetTemperature` selects
temperature-based internal-energy initialization and takes precedence over
pressure for energy construction; otherwise `rho` and `p` define the energy.
The framework resets `has_temperature` before every `Init` call.

### `ProblemHelper`

Public functions are:

```cpp
void ProblemHelper::SetupNetworkAndFractions(
    SimConfig &config,
    SpeciesManager &specs,
    std::vector<double> &default_X);

double ProblemHelper::GetPressureFromRhoT(
    const SimConfig &config,
    const SpeciesManager &specs,
    double rho,
    double temperature,
    const double *mass_fractions);

double ProblemHelper::GetRootCellWidth(
    const SimConfig &config,
    int logical_axis);

struct ProblemHelper::IsentropicState {
    double rho;
    double temperature;
    double pressure;
    double sound_speed;
};

ProblemHelper::IsentropicState
ProblemHelper::GetIsentropicStateAtPressureFactor(
    const SimConfig &config,
    const SpeciesManager &specs,
    double reference_rho,
    double reference_temperature,
    const double *mass_fractions,
    double pressure_factor);
```

Call network setup before manually registering other species. It calls a
network’s `RegisterSpecies` when the manager is empty. Pressure conversion
performs runtime EOS dispatch and belongs in `Setup`.

`GetRootCellWidth` returns the physical width of one active root-level cell on
the one-based logical axis `1`, `2`, or `3`. It uses the configured root-block
count and the compiled active block extent. In the current layout, each block
has `16` active cells per direction plus four guard cells on each side
(`16 + 8` stored cells along x); the eight guard cells are not part of the
physical domain width. Use this function when a case needs cell-average
initialization instead of including the internal `AmrDefines.h` header.

The isentropic helper keeps `mass_fractions` fixed, interprets
`pressure_factor` as `P_target/P_reference`, and returns the matched density,
temperature, pressure, and sound speed. It uses the active EOS and the common
EOS-policy path described below; it does not assume an ideal gas. The operation
is intentionally local and rejects a solution farther than `0.25` in
`ln(rho)` from the reference. Both EOS helpers are setup-time operations, not
per-cell `Init` or timestep-loop calls.

`ProblemHelper::detail::PopulateState` is an internal initialization bridge.

## Source-extension interfaces

All interfaces below require source changes, registration changes, a complete
rebuild, and new validation evidence.

### Flux policy — Source extension

Each runtime flux is a template on a reconstruction policy and supplies:

```cpp
static std::string name();
static constexpr int NG;

template <typename EosType>
static void compute_fluxes(
    const FluidState &state,
    const EosType &eos,
    const Grid &grid,
    std::vector<FluidVector> &flux_out,
    std::vector<double> &species_flux_out,
    int direction,
    double entropy_fix_coefficient = 0.0);
```

Register a new template in `DispatchImpl::select_flux`. Flux arrays use face
indices compatible with `TimeIntegration::accumulate_divergence` and AMR flux
registration; species flux is flattened as `species * total_size + face_index`.

### Reconstruction policy — Source extension

The concrete policies provide:

```cpp
static std::string name();
static constexpr int NG;
static std::pair<FluidVector, FluidVector>
run(const FluidState &state, int left_cell_index, int stride = 1);
static void run_species(
    const FluidState &state, int left_cell_index, int species_count,
    double *X_left, double *X_right, int stride = 1);
```

Register aliases in `DispatchImpl::select_reconstruction`, update
`determine_required_ng`, keep `NG <= amr::MAX_NG`, and define a physically valid
coarse/fine policy. Current wide-stencil policies are locally replaced by
MUSCL-MinMod at coarse/fine faces.

### Hydro integrator and solver boundary — Source extension/Internal

The type-erased block operator is `Numerics::IHydroSolver`:

```cpp
virtual void evaluate_patch(
    amr::AMRControl*, int block_id,
    const FluidState&, const Grid&, double dt,
    std::vector<FluidVector>&, std::vector<double>&,
    const Physical::Gravity::IGravityPolicy*,
    const NumericsConfig&, double flux_weight,
    void *execution_stream) const = 0;

virtual void update_patch(
    const FluidState &old_state, const FluidState &current_state,
    FluidState &new_state,
    const std::vector<FluidVector>&, const std::vector<double>&,
    const Grid&, double old_weight, double flux_weight,
    const NumericsConfig&, void *execution_stream) const = 0;
```

An integrator exposes a static templated `solve(AMRControl&, dt, BCPolicy&,
gravity, hydro, NumericsConfig)` and is registered by adding an isolated dispatch
translation unit plus the selection in `SolverDispatch.cpp`. Reflux stage weights
must match the RK quadrature and flux registration.

### EOS policy — Source extension

Project-owned physical constants have one CPU/CUDA definition in
[`PhysicalConstants.h`](../src/physics/constant/PhysicalConstants.h), organized
by discipline with explicit units. The current set uses SI definitions and
CODATA 2022, not a different constant profile per EOS. Pi delegates to C++20
`<numbers>` and derived radiation/Gaussian-charge quantities reuse the shared
fundamentals. See the [constants and data boundaries](../src/physics/constant/README.md)
before adding values: external tables and deferred reaction-network data are
not regenerated by changing this header. Arbitrary code units are not
automatically converted. Numerical comparisons must identify their constants;
raw-bit snapshots using different values are not reference results for this set.

EOS dispatch uses static duck typing. `src/physics/eos/eos.h` lists the expected
surface. Methods exercised across hydro, initialization, burn, diffusion, and
diagnostics include:

```cpp
double get_gamma(const double *X) const;
double get_eta(double rho, double T, const double *X) const;
double get_pressure(const FluidVector &U, const double *X) const;
double get_temperature(double rho, double e, const double *X) const;
double get_pressure_from_rho_e(double rho, double e, const double *X) const;
double get_eint_from_T(double rho, double T, const double *X) const;
double get_sound_speed(const FluidVector &U, double p, const double *X) const;
double get_total_energy_primitive(
    double rho, double u, double v, double w, double p, const double *X) const;
double get_pressure_from_rho_T(double rho, double T, const double *X) const;
double get_cv(double rho, double T, const double *X) const;
double get_dp_drho_e(double rho, double e, const double *X) const;
double get_dp_de_rho(double rho, double e, const double *X) const;
void evaluate_state(eos_state_t &state) const;
const SpeciesManager *get_species_manager() const;
```

`evaluate_state` is the canonical thermodynamic-state contract. For every
valid `(rho,T,X)` input it must fill finite `P`, `E`, `cv`, `sound_speed`,
`dp_drho`, and `dp_dT`; pressure, specific internal energy, `cv`, and sound
speed must be positive. `dp_drho` means `(dP/drho)_T`, while `dp_dT` means
`(dP/dT)_rho`. Free-energy tabular policies derive these quantities from one
interpolated Helmholtz potential. Native EOSDriver tables retain derivatives
of their source interpolant; normalized tables require the strict free-energy
contract. The separate `get_dp_drho_e` method holds internal energy fixed. See the
[normalized HDF5 contract](../src/physics/eos/TabularEOS.md).

All policies receive the same fixed-composition isentrope algorithm from
`eos_utils::get_isentropic_state_at_pressure_factor` in `eos_Utils.h`. It
integrates

```text
d ln(T) / d ln(rho) |_s,X = (dP/dT)_rho,X / (rho cv)
```

with RK4 and solves for the target pressure in `ln(rho)` using
`Gamma1=rho*c_s^2/P`. A new EOS implements `evaluate_state`; it must not copy or
special-case the isentrope solver. This shared utility is a source-extension
interface and is not included directly by simulation cases. Case code reaches
it only through `ProblemHelper` and the two stable public headers.

Check the exact overload set against every EOS implementation. `eos.h` documents
the duck-typed surface. Register new types in `EOSDispatcher::dispatch_eos`.

### Gravity policy — Source extension

Derive from `Physical::Gravity::IGravityPolicy`:

```cpp
virtual void add_sources_on_patch(
    std::vector<FluidVector> &dU,
    const FluidState&, const Grid&, double dt,
    void *execution_stream = nullptr) const = 0;
```

Register construction in `make_gravity(config, GravityId)`, using the gravity ID
from the resolved execution plan. Parameter names and aliases are resolved before
factory construction, not reparsed inside the factory. External gravity is a constant logical
vector evaluated inside every hydro RK stage. Self gravity prepares one composite
Poisson solve from the actual density input of each RK stage. Momentum uses cell
acceleration; energy work uses the actual Riemann mass flux and compatible face
acceleration. This basic coupling has convergent total-energy error, not exact
conservation of gas plus gravitational energy. See [gravity validation](../validation/README.md#gravity).

The CPU/CUDA solver requires dyadic root cell extents, native spacing ratio
at most two, 2:1 leaf balance and at most 64 unknowns at its smallest uniform
coarse level. Unsupported geometry fails before field publication. Poisson caches
are separate from fluid storage and are rebuilt on topology changes. Plot output
adds cell-centered `GPOT` (`cm^2/s^2`) and `GACX/Y/Z` (`cm/s^2`) for active axes;
`gravity_solves.tsv` records every domain solve. Configuration/case/AMR preview
does not solve gravity, and the fluid resource estimate excludes gravity workspaces.

Checkpoints record gravity type, boundary and active physical/solver controls. Incompatible gravity settings or unsupported checkpoint formats are rejected.
Potential and acceleration are reconstructed from the saved density after restart;
they are not checkpoint state. A cold solve preserves deterministic restart behavior.

### Network, ODE, and linear solver — Source extension

Network types define compile-time sizes and species metadata such as
`NUM_SPECIES`, `ODE_NEQ`, `SPECIES_NAMES`, `AION`, `ZION`, plus the static
`eval_rhs`, `eval_jacobian`, temperature-derivative, registration, and initial
fraction functions consumed by the burn solvers and `ProblemHelper`.

An ODE wrapper has the template form

```cpp
template <typename NetType, typename MatrixType, typename LinearSolver>
struct Solver_NEW {
    template <typename EOSType>
    static bool integrate(
        double *X_ODE, double rho, double dt_target,
        const EOSType &eos, const BurnConfig &config, double &dt_recommended);
};
```

The four Timmes-derived built-ins remain registered directly. Custom
pynucastro networks use a user-maintained recipe based on
`examples/network/CustomNetworkRecipe.py` and the generator
`tools/network/GenerateNetwork.py`. Each valid lowercase `NETWORK_ID` creates
an isolated package under `src/physics/network/custom/<id>/`. IDs beginning
with `aprox` or `iso` are reserved. Existing-ID replacement requires
`--replace` and preserves the previous package under `.backup/`. CMake
discovers any number of coexisting packages through its generated registry.
A run selects exactly one with `network_name = custom:<id>`.

Burn factories consume the network, ODE and linear-solver IDs from the shared
`ResolvedExecutionPlan`. Extend policy registration and capability resolution
when adding a method; do not add a second factory that interprets the same
configuration strings. The concrete network and ODE mathematical bodies remain
independent of that selection step.

The documented generator and validation recipes use pynucastro 2.12.0. See
the [network setup](../validation/README.md#burning-and-networks) for
the matching Python environment and build commands.

The adapter converts pynucastro molar RHS/Jacobian entries to ARCH mass-fraction
form, carries nuclear/weak-neutrino energy into the ODE RHS, and namespaces the
generated SimpleCxx headers. Recognized weak tables include the rho*Ye
composition chain rule and signed energy-source gradient. Generated NSE
eligibility is checked from nuclear data, detailed-balance pairs and the rank
of the strong-reaction conservation constraints. The initial supported model
is unscreened, weak-free, ground-state equilibrium; temperature-dependent
partition functions require an excitation-energy closure not supplied here.
Missing or incompatible metadata leaves ordinary ODE burning available with
`use_nse=auto` or `false`. See the [package contract](../src/physics/network/custom/README.md).
The complete-RHS temperature Jacobian uses the shared
fourth-order difference policy with a precision-derived step and boundary stencil.
The generator removes only compile-time literal-zero Jacobian calls;
runtime numerical zeros remain structural entries for safe KLU refactorization.
The default `NUCLEI` path retains disconnected requested nuclei as inert
species and rejects duplicates. CMake validates the automatically generated
contract metadata, including `generator_version`, and checks the declared
sparsity and nucleus ordering against the
[package contract](../src/physics/network/custom/README.md). These fields are
written by the generator, not runtime settings to select by hand.
Networks that integrate signed
weak losses add a source-integral state using the same BE_NR/BD/ROS4 stages, error control and
rollback; accepted energy includes both nuclear energy and that integral.
Controlled Urca trajectories pass independent reference checks with both
constant-cv and Helmholtz closure. Representative generated-network Helmholtz
applications also pass on both backends; their workload scope, original error
budgets and reproduction commands are in [network validation](../validation/README.md#burning-and-networks).
AMR and restart have their own [application acceptance records](../validation/README.md#adaptive-mesh-refinement).

Device-capable packages use one portable math header shared by the
ordinary C++ adapter and CUDA instantiations. It preserves the generated
reaction expressions and their nuclear-data convention. Energy weights derive
from the emitted masses/conversion, with a conserved-baryon mass offset to
condition their dot product. Recognized small immutable metadata is
device-callable without dereferencing Host globals. Explicit views give both
backends access to embedded weak tables: CPU functions borrow host data, while
CUDA storage managers upload and retain device data across grid-storage changes. Interpolation and
reaction/ODE math are maintained once.
Per-package include guards and scoped screening macros allow packages to
coexist. The symbolic Jacobian structure comes from declared writes (after
literal-zero pruning), not from sampling numerical nonzeros; unrecognized
write indices are rejected. CMake enables CUDA execution only when the package
passes the device-math contract checks and its manifest declares
`device_callable_math=true`. Accepted packages without that contract are CPU-only;
unrecognized weak layouts are rejected before writing the final package.
Portable generation does not remove the
scientific qualification or custom NSE limitations above,
and focused math/solver smoke checks do not qualify an integrated trajectory.

Matrix and solver policies are independent template parameters. `DenseWrap` is
the dedicated fixed-size backend for at most 31 total ODE equations
(`BurnLimits::MAX_ODE_NEQ`); `SparseWrap` retains a CSC symbolic pattern and
uses KLU analyze/factor/refactor/solve. Parsing leaves `linear_solver = Auto`
unchanged; each backend resolves it during capability checks. At or below 31
total equations both backends select DenseLU; above 31, CPU selects SparseKLU
and CUDA selects cuDSS. Explicit SparseKLU is CPU-only and
explicit cuDSS is CUDA-only. An explicit CPU+cuDSS or CUDA+SparseKLU pair is
rejected during capability resolution, before backend construction; with
`compute_backend = auto`, an explicit solver can therefore select only its
compatible backend. Explicit DenseLU rejects a larger system. Count all species,
temperature and auxiliary source states: the isotope limit is 30 without a
source integral, 29 with one, not an unconditional species-only cutoff.

SparseKLU requires a KLU-enabled build. CUDA cuDSS requires the optional 0.8
library to be linked and the network to be registered for device execution.
The CUDA executor reuses the
shared BE_NR/ROS4/BD ODE continuations; only memory, batched execution, and
library-specific sparse operations are backend-specific. The CUDA route uses a
declared CSR pattern, bounded per-lane workspace and memory-budgeted factor
storage. It does not use a dense `N*N` entry-to-slot table. CPU `SparseWrap`
stores CSC values and an `N*N` integer lookup. Memory
requirements depend on sparse fill-in and the active workload. For very large
networks, model reliability depends on the isotope set, reaction data and their
range of applicability; current coverage is recorded in
[network validation](../validation/README.md#burning-and-networks).

After generating or replacing a package, rerun CMake. Use `--check` before
writing, and use `-DARCH_CUSTOM_NETWORKS="id1;id2"` to restrict expensive builds.
The generic source scan excludes the custom subtree, so only selected adapter
sources are compiled. The generator itself needs pynucastro only at generation
time; ARCH has no runtime Python dependency. Generated-network checks across
network sizes are centralized in
[validation/network](../validation/README.md#burning-and-networks).

### Diffusion — Source extension/Experimental

`dispatch_diffusion(config, DiffusionIntegratorId, next_step)` consumes the
integrator ID resolved by the shared policy-selection path. It constructs the
selected integration policy without parsing the parameter string again.

Single-block integrators provide:

```cpp
static void integrate(
    FluidState&, const auto &eos, const Grid&, const SimConfig&,
    double dt, double dt_forward_euler, const auto &boundary_handler);
```

Composite AMR entry points are:

```cpp
Numerics::Diffusion::advance_amr_rkl1(...);
Numerics::Diffusion::advance_amr_rkl2(...);
```

RKL stage mathematics is exposed through `DiffFunction::RKLOrder`,
`compute_stages`, `usable_max_stages`, `stable_step`, and `get_rkl_coeffs`.
`DiffFlux` owns thermal, viscous, and species fluxes. Multi-block stages require
boundary application, ghost exchange, coarse/fine flux registration, reflux,
and post-reflux synchronization.

### AMR — Internal/source extension

`AMRControl` owns `MemoryPool`, `AmrTree`, `GhostExchange`, and `FluxRegister`.
Direct case access is unsupported. `amr::BLOCK_NX/NY/NZ` are 16,
`amr::MAX_NG` is 4, and x storage is padded to 32. Changing these constants affects
allocation, IO shape, reconstruction reach, and the active CUDA device layout.

## HDF5 and restart format

### Plot file

File attributes:

```text
time        double
dim         int
geometry    string
```

Datasets:

```text
Grid/x, Grid/y, Grid/z       physical Cartesian cell-centre coordinates
Grid/level                   AMR leaf level per block
Grid/morton                  Morton code per block
Data/<requested field>       [block, z?, y?, x] interior-cell arrays
```

Species datasets use their registered names. When selecting a composition field
in a plotting tool, use that name rather than assuming an `X_` prefix.

`HDF5Writer` logs PLT write failures and continues the simulation.

### ARCH checkpoint

#### SRHD files

SRHD plot files include `D` (lab baryon density), `SX/SY/SZ`, `TAU` (energy density minus `D c²`) and `W`. When requested, `DENS` is proper density, `ENER` is `TAU`, and `ENUC` is binding release per unit baryon mass and lab time. Conducting runs also write signed `QHEAT` in erg/cm²/s and `KAPPA` in erg/cm/s/K. The v8 checkpoint stores the proper flux divided by c as `Q`, with an explicit heat layout and unit. Restart requires matching model, field layout, EOS and trajectory controls. Never switch equations by reusing a checkpoint.

#### Newtonian checkpoint

An ARCH checkpoint contains the complete state needed to resume a simulation.
Both backends use the same reader and writer. The reader checks the file's
internal schema identifier and the required fields below; incomplete or
unsupported input is rejected before restoring the simulation.

Newtonian checkpoint format is 7. Required `boundary_identity` records face types, case/callback source digests and scientific custom inputs; missing or changed identity rejects restart. Absolute source paths and backend choice do not affect compatibility. Boundary accounting restarts at process launch; see [boundary diagnostics](guides/UserBoundaries.md#backends-accounting-and-restart).

Attributes include `checkpoint_version`, `time`, `step`, `chk_index`,
`plt_index`, `dim`, `geometry`, `num_species`, `cells_per_block`, `dt_old`,
`dt_burn`, `resume_after_regrid`, `eos_type`, `ideal_gamma`, `burn_enabled`,
`active_network`, `nse_enabled`, `eos_table_path`, and `eos_table_sha256`.
Checkpoint `eos_type` records the resolved canonical policy (`ideal`,
`helmholtz`, `tabular3d`, or `tabular4d`), so automatic table-rank dispatch is
part of restart identity rather than the raw `tabular` configuration spelling.
`active_network` is `none` when burning is disabled. The timestep values restore growth,
the burn limit carried into the next macro step, and loop phase without
repeating a completed regrid or step-based output event. The table path is
audit metadata; compatibility uses the SHA-256 content identity, so an
unchanged table may move between installations. For a component-completed EOS,
this identity includes the source interpretation and any electron supplement
actually used, not only the main table's file hash. The table loader fingerprints
the effective source identity before and after loading, binds cached owners to that digest, and the
immutable identity passed to every checkpoint therefore describes the bytes
actually resident in the EOS owner rather than a later path lookup.

Datasets:

```text
Blocks/level
Blocks/logical_x1, logical_x2, logical_x3
Data/rho, Data/mom_u, Data/mom_v, Data/mom_w, Data/eng, Data/enuc_rate
Data/rhoX, Data/X    [species, block, interior cell]
Species/name, Species/A, Species/Z, Species/gamma, Species/Cv
```

Current checkpoints also require `state_controls`, `state_repairs`, and the triggering
block, position, stage and time attributes. Older formats are rejected. All restored states
and diagnostics are validated before replacing the AMR mesh.

`Data/X` preserves the native mass fractions used by both backends. The reader
checks that they reproduce the stored `rhoX`; restoring them directly avoids
roundoff from multiplying and then dividing by density. The writer saves both
representations.

Restart compatibility checks dimension, geometry, cells per block, EOS policy,
ideal-gas gamma where applicable, reaction-network identity, EOS-table content,
gravity policy/boundary and controls (G, solve tolerances and cycle limit for
self gravity, or acceleration for external gravity), burn and NSE enablement,
and every ordered species name and thermodynamic
property. `ENUC` is persisted
because it is restart-relevant when it drives dynamic refinement. Structural
or scientific-identity mismatches throw before hierarchy publication.
Step-zero and already-final restarts do not
duplicate initial/final files. CPU/CUDA both read and write this same Host
schema; the backend name is intentionally not part of compatibility.

Scientific identity, `Data/enuc_rate`, timestep-controller metadata and native
`Data/X` for active species are required. Missing fields, invalid shapes or
values, and disagreement between `Data/X` and `Data/rhoX` are errors; the reader
does not synthesize an unverified identity, zero-fill missing burn energy or
reconstruct missing mass fractions. A fresh simulation initializes its own
`RunState` and does not use these restart rules.

State-control identity includes state bounds, timestep controls, Coulomb fraction and wave-speed choice. An older identity or different control values cause rejection before mesh replacement. Continue an earlier trajectory with its originating executable, or initialize a new current case.

## Known limitations

- Verification results apply to the tested workloads and configurations
  described in the [validation index](../validation/README.md), which also
  records combined acceptance status.
- Generated CUDA networks must satisfy the
  [device-math package contract](../src/physics/network/custom/README.md), including
  the `device_callable_math=true` declaration. Accepted host-only packages support
  CPU execution only.
  Generated NSE requires the documented equilibrium-model eligibility; it is not
  a promise that every correct kinetic network admits an NSE bypass.
- See [self-gravity domains](#self-gravity-domains) for geometry, boundary and root-grid constraints. External mass sources remain outside this capability. [AMR and plot variable vocabulary](#amr-and-plot-variable-vocabulary) gives Jeans field/refinement conditions and tested scope; [gravity validation](../validation/README.md#gravity) records coupled and performance scope.
- Runtime selection is string based, and several policy surfaces are compile-time
  or duck-typed contracts rather than a stable public ABI.
- State repair and interface limiting can change conserved quantities; inspect
  recorded repair amounts, the resolved configuration and diagnostics. Malformed
  inputs and unknown policies are rejected during configuration resolution.
- Formal Plotfiles embed completed-publication markers, typed configuration/case/
  build/binary/EOS identities, field units and native cell bounds/measures.
  Interpret provenance within its declared executable and build scope; record
  runtime environments and external dependencies separately. `unknown` fields
  in an older candidate indicate incomplete provenance and do not establish
  formal-publication eligibility. Checkpoints embed the restart-critical
  EOS/table/network/species identity; Release flags do not guarantee bitwise
  reproducibility across machines.
- Case builds assume the `simulation/<Case>/` layout. Plot write, close or
  publication failures propagate through Core with a nonzero exit status and
  no successful publication result. Only a successfully closed and atomically
  published final file qualifies as complete; leftover temporary or partial
  files are not authoritative complete Plotfiles.
- Sedov deposits a normalized continuous finite-radius profile at cell centres,
  so its discrete injected energy remains resolution dependent.

## Source map

Use the [source guide](../src/README.md) for module-level navigation and the
[runtime index](../src/cuda/runtime/README.md) for CUDA's functional groups.
The table below points to the shared interfaces rather than duplicating the
directory inventories.

| Area | Primary files |
| --- | --- |
| application entry | `src/main.cpp` |
| parameter loading | `src/core/config/ConfigParser.h`, `src/core/config/RuntimeParams.h` |
| case registration/public facade | `src/core/config/UserInterface.h`, `ProblemRegistry.h`, `ProblemHelper.h/.cpp` |
| case adapter | `src/interface/GenericProblem.h`, `ProblemGenerator.h` |
| case-facing data | `src/data/UserTypes.h`, `GlobalDefs.h`, `physics/species/Species.h` |
| conserved storage | `src/data/FluidState.h` |
| coordinates/metrics | `src/grid/Grid.h`, `GridMetrics.h` |
| AMR | `src/amr/` |
| runtime composition | `src/driver/SolverDispatch.cpp`, `driver/dispatch/`, `Driver.h` |
| hydro time stepping | `src/numerics/integrator/` |
| flux/reconstruction | `src/numerics/flux/`, `src/numerics/reconstruction/` |
| diffusion | `src/numerics/diffusion/` |
| burn/ODE/linalg | `src/numerics/burnsolver/`, `src/numerics/linalg/` |
| EOS/gravity/network/NSE | `src/physics/` |
| third-party provenance and retained terms | `THIRD_PARTY_NOTICES.md`, `LICENSES/` |
| plot/checkpoint | `src/io/plot/`, `src/io/chk/`, `src/io/hdf5/` |
| benchmarks | `simulation/Sod/`, `simulation/Sedov/` |
| verification and validation records | `validation/` |
