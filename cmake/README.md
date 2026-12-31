# Build modules

[CMakeLists.txt](../CMakeLists.txt) declares the build order. These modules run in the project directory and share its source-property scope. User commands, platform dependencies and installation are documented in the [build guide](../docs/guides/Build.md).

## Target ownership

| Module | Responsibility |
| --- | --- |
| [HydroModels.cmake](project/HydroModels.cmake) | Validate `NEWTONIAN` (the default), `SRHD` or `BOTH` before compiler and dependency discovery. |
| [HydroCases.cmake](project/HydroCases.cmake) | Select built-in case directories and generate the private table for diagnostics. Local cases keep their own registrations. |
| [BuildOptions.cmake](project/BuildOptions.cmake) | C++ standard, options, compiler cache, optimized-build policy and IPO linker selection |
| [BuildResources.cmake](project/BuildResources.cmake) | Effective host CPU and available memory probes, including Linux affinity and cgroup v2 limits |
| [BuildScheduling.cmake](project/BuildScheduling.cmake) | CUDA and host Ninja pool budgets, numeric overrides and defaults for precompiled headers and links |
| [Application.cmake](project/Application.cmake) | Unidirectional layered static targets (`arch_core`, `arch_numerics`, `arch_physics`, `arch_io`, `arch_driver_runtime`, `arch_solver_dispatch`, `arch_api`), `include/`-scoped `arch_cases` objects, numerical build contract, run identity and Windows helpers |
| [BuildIdentity.cmake](project/BuildIdentity.cmake) | Source ownership and configured C/C++/CUDA/resource-compiler identity |
| [Newtonian.cmake](project/Newtonian.cmake) | Newtonian initialization, gravity, diffusion and the binding objects archived in `arch_solver_dispatch`. `arch_hydro_common` builds the independent material and numerical layers. |
| [Srhd.cmake](project/Srhd.cmake) | Bind the initializer when building SRHD alone. The shared application list selects SRHD evolution, checkpoint and plot objects. |
| [CustomNetworks.cmake](CustomNetworks.cmake) | Generated-package checks and shared network registry |
| [HostTests.cmake](tests/HostTests.cmake) | CPU and tooling tests; deferred I/O regression registration |
| [CudaBackend.cmake](cuda/CudaBackend.cmake) | CUDA/cuDSS discovery, source owners, per-target pool selection and dependency ordering |
| [CudaNewtonian.cmake](cuda/CudaNewtonian.cmake) | Selected Newtonian gravity, flux families and diffusion owners. The backend orders the selected archive members. |
| [CudaNewtonianObjects.cmake](cuda/CudaNewtonianObjects.cmake) | Collect the selected Newtonian CUDA owners, including the original combinations of EOS, fluxes and burn routes. |
| [CudaSrhd.cmake](cuda/CudaSrhd.cmake) | Build `arch_cuda_srhd` from material owners, host control, transport and reaction. This target can be built before the final executable. |
| [SrhdTests.cmake](tests/SrhdTests.cmake) and [SrhdCudaTests.cmake](tests/SrhdCudaTests.cmake) | Host reference tests and device coverage for the chosen SRHD implementation |
| [CudaTests.cmake](tests/CudaTests.cmake) | Device tests when CUDA and testing are enabled |
| [Studio.cmake](studio/Studio.cmake) | Optional Linux/Windows Electron assets, runtime, launcher and portable package |
| [Dependencies.cmake](dependencies/Dependencies.cmake) | OpenMP, HDF5, HighFive and KLU linkage |
| [Prepare.cmake](dependencies/Prepare.cmake) / [PrepareHdf5.cmake](dependencies/PrepareHdf5.cmake) | Explicit native tool selection and HDF5 C/zlib validation or ABI-specific preparation |
| [WindowsRuntime.cmake](project/WindowsRuntime.cmake) | Shared Core/Studio DLL directories, compiler environment and CLI `arch-env.cmd` |
| [LinuxTools.cmake](studio/LinuxTools.cmake) / [WindowsTools.cmake](studio/WindowsTools.cmake) | Emits platform-local tool manifests (`linux-tools.json` / Windows desktop tool paths) for Studio Host and Main |

Tests follow the selected models. Host tests are declared before the optional CUDA backend. With Newtonian support, `arch_register_io_regression_tests()` runs after dependency discovery for tests requiring HDF5 and KLU. Production presets leave test targets disabled unless requested.

The `<linux|windows>-<core|desktop>[-with-cuda]` profiles write to `build/<profile>/`. Their explicit preparation step publishes `prepared-toolchain.cmake` there; normal configuration and compilation remain CMake operations. Core preparation needs no Node or PE inspector. HDF5 preparation reuses a native C/zlib installation only after a link/run probe; HighFive and KLU retain their existing dependency owner.

The dependency module reduces repeated SuiteSparse status messages unless an explicit log level or verbose build is requested. It restores the log level before ARCH's summary. See [build output](../docs/guides/Build.md#build-output) for full logs.

## Compiler contract

Configure [CUDA job pools](../docs/guides/Build.md#parallel-compilation-and-memory) before declaring any targets. Charge the depths of all independent pools to a single host budget. New CUDA objects, generated routes, tests, precompiled headers and links share the heavy pool. Move an owner to the regular pool only after measuring its compiler process tree alongside a large network. Keep the backend and driver completion stamps even on single-slot hosts. Pool selection must leave source registration, archive order, numeric options and runtime choices unchanged.

Release optimization and the host instruction set come from the CMake toolchain or the caller's per-language flags. Supported LTO/IPO is enabled for optimized configurations. The shared `arch_build_contract` applies `-fno-fast-math -fno-math-errno -ffp-contract=off` to GNU/Clang, `/fp:strict` to MSVC, and the corresponding host settings and strict device flags to NVCC. Keep the contract on both compilation and final linking. Build concurrency controls memory demand.

`arch_run_identity` provides UUID generation to the I/O owners and their tests. Linux uses `getrandom` and Windows uses system CNG entropy. Targets that compile `SparseWrap.h` link `arch_klu`, whose `<klu.h>` dependency stays private to `SparseWrap.cpp`. Explicit target links to `arch_build_contract` keep `ARCH_HAS_KLU` and strict floating-point options consistent across translation units without exporting internal `src/` paths to `simulation/` (`arch_cases`). Windows application and Host-test executables share a private UTF-8 manifest.

The Plotfile test's `std::regex` entry translation unit uses `-fno-lto` on UCRT64/GCC 16.2.0 because that combination fails IPO. The exception is limited to that test source; production, writer/fingerprint objects and strict floating-point settings retain their normal contract.

## CUDA registration

- [CudaBurnNetworks.cmake](cuda/CudaBurnNetworks.cmake) supplies one built-in and generated-network compilation inventory.
- [CudaBurnDenseRoutes.cmake](cuda/CudaBurnDenseRoutes.cmake) and [CudaBurnSparseRoutes.cmake](cuda/CudaBurnSparseRoutes.cmake) register network/EOS owners and bind the shared burn implementations.
- [Templates](templates/README.md) emit thin C++ bindings into the build directory.
- [CudaCodeImages.cmake](cuda/CudaCodeImages.cmake) resolves the image set used by compilation and runtime compatibility checks.
- [FindCuDSS.cmake](dependencies/FindCuDSS.cmake) locates headers/libraries and defines the imported target. A runtime route also requires its registered implementation.

cuDSS discovery is optional. `ARCH_REQUIRE_CUDSS=ON` makes its absence a configuration error; with testing enabled, `arch-check-cudss` builds and runs the four provider checks and requires an available GPU. Ordinary CUDA and compact DenseLU routes do not depend on cuDSS. Run policy reports the selected backend and sparse provider through the shared Core checks.

Reuse compile pools and the numerical contract when adding a route. Keep each source's object owner explicit; host and device language choices remain distinct. Runtime policy selection belongs to the C++ factory. See [test registration](tests/README.md) for new checks.

## Studio and native Windows helpers

`ARCH_BUILD_STUDIO` defaults to `OFF`. Enable it in an existing Core tree to reuse its CPU/CUDA configuration. The optional targets are `arch-studio-assets`, `arch-studio-runtime`, `arch-studio` and `arch-studio-package`. `arch-studio` owns the Core and Windows helper dependencies, so callers build one target. Dependencies and assets have separate stamps: ordinary source edits reuse npm packages. The same packaging flow produces native Linux or Windows x64 portable directories; see the [Studio build instructions](../docs/guides/Build.md#studio-desktop).

On Windows, `arch_windows_process` supplies Job ownership and creation-time process identity. `arch_windows_build_publish` provides handle-based file publication, config publication and Plotfile read leases. Both use `src/core/files/WindowsDirectoryPins.h` and install beside ARCH. Run inherits only explicit lease/pin handles. Scientific parsers and serializers remain in their existing owners.

The process helper links `advapi32`, `shell32`, `ole32` and `uuid`; the publication helper links `ntdll` and `advapi32`. Test-only fault injection belongs to `arch_windows_build_publish_test` and is absent from the installed helper. The independent Run terminal is a runtime facility. Core CLI and Studio share the runtime directories and linked cuDSS DLL list from `WindowsRuntime.cmake`; Studio adds Node, GNU objdump and helper paths to its Main-private JSON. Generated source launchers select that file automatically, while explicit trusted environment overrides remain available. Machine-specific paths stay in the build tree and are excluded from generic portable packages.

## Link provenance

`ARCH_EMIT_LINK_DEPENDENCIES=ON` asks the selected linker to write `ARCH.link.d` in Makefile format. It defaults to `OFF`; unsupported linkers fail explicitly. GNU `windres` also emits preprocessing dependencies and binds the manifest resource to its object.

GNU provenance builds can additionally set `ARCH_RETAIN_LTO_LINK_INPUTS=ON`. This requires link-dependency emission and keeps the linker plugin's generated LTO inputs available for fingerprinting. It preserves IPO and floating-point flags, consumes local disk, and requires a persistent `TMPDIR`. The prepared GNU Core/desktop profiles and Host-managed GNU CPU profiles enable both options. A manual tree can select them explicitly when adding Studio. Native Windows GNU LTO requires an ASCII build/retention path; runtime paths may contain spaces and Unicode.

Compiler/linker support determines evidence coverage. See [platform support](../docs/releases/PlatformSupport.md) for freshness status and qualified toolchains, and the [build guide](../docs/guides/Build.md#optimization-compilers-and-target-gpus) for compiler selection.
