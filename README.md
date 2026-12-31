# ARCH: Adaptive Reactive CUDA Hydrodynamics

[简体中文](README.zh-CN.md) · [Documentation](docs/README.md)

[![C++20](https://img.shields.io/badge/standard-C%2B%2B20-blue.svg)](docs/guides/Build.md)
[![Build](https://img.shields.io/badge/build-CMake-orange.svg)](docs/guides/Build.md)
[![CPU CI](https://github.com/Shiro-Akane/ARCH/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Shiro-Akane/ARCH/actions/workflows/ci.yml)
[![CUDA](https://img.shields.io/badge/CUDA-supported-success.svg)](docs/CudaBackendStatus.md)
[![ARCH code: MIT](https://img.shields.io/badge/ARCH_code-MIT-yellow.svg)](LICENSE)

ARCH models compressible fluid motion, heat transfer and nuclear reactions. It uses finite-volume methods and adaptive mesh refinement (AMR) to resolve evolving flow structures. CPU and CUDA share the physics and mathematical implementation.

Linux, including WSL2, is the recommended platform for scientific work. Native Windows 11 x64 also supports CPU and CUDA runs. You can run ARCH from the command line or use the optional Studio desktop. Tested configurations are listed in [platform support](docs/releases/PlatformSupport.md).

## Build

For a first calculation, build the CPU program. The Sod example runs on an ordinary computer with no GPU or external physics tables. Follow the instructions for your operating system. The three CMake commands prepare the libraries, configure the build, then compile ARCH. The first build may take a while to download and compile dependencies.

New builds default to Newtonian hydrodynamics. On the `physics/srhd` branch, use `--branch physics/srhd` in the clone step below and add `-DARCH_HYDRO_MODELS=BOTH` to the configure step to include the [1D Cartesian SRHD examples](docs/Reference.md#switching-fluid-models). For SRHD alone, see [staged compilation](docs/guides/Build.md#hydrodynamics-and-staged-compilation). Sod needs the Newtonian solver.

### Linux or WSL2

On Ubuntu 24.04, open a Linux terminal and install the build tools:

```bash
sudo apt-get update
sudo apt-get install --no-install-recommends build-essential cmake ninja-build git git-lfs libhdf5-dev
```

Choose a folder for the source and run the following commands. If you already have a checkout, open its `ARCH` directory and start at the first `cmake` line.

```bash
git clone --branch main --single-branch https://github.com/Shiro-Akane/ARCH.git
cd ARCH
cmake -DARCH_PROFILE=linux-core -P cmake/dependencies/Prepare.cmake
cmake --preset linux-core
cmake --build --preset linux-core
```

The program is now at `build/linux-core/bin/ARCH`. Keep this terminal open for the first run.

### Native Windows 11 x64

Install [Git for Windows](https://gitforwindows.org/) and [MSYS2](https://www.msys2.org/). With MSYS2 in its default folder, `C:\msys64`, open **MSYS2 UCRT64** from the Start menu. Update MSYS2 with `pacman -Syu`. If the update asks you to close the terminal, reopen UCRT64 and run the update again. Then install the compiler and build tools:

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libgomp mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

In File Explorer, open a local folder where you can keep the source, for example `C:\src`. Type `cmd` in the address bar and press Enter to open **Command Prompt** there. The first line selects the UCRT64 tools for this window. If the source is already on your PC, run the `set` command, change to your existing `ARCH` directory and continue at the first `cmake` line.

```bat
set "PATH=C:\msys64\ucrt64\bin;%PATH%"
git clone --branch main --single-branch https://github.com/Shiro-Akane/ARCH.git
cd ARCH
cmake -DARCH_PROFILE=windows-core -P cmake/dependencies/Prepare.cmake
cmake --preset windows-core
cmake --build --preset windows-core
```

The program is now at `build\windows-core\bin\ARCH.exe`. Keep Command Prompt open. The first run below starts by loading the DLL paths for this build.

To enable GPU execution later, use `linux-core-with-cuda` on Linux or WSL2. On native Windows, use `windows-core-with-cuda` in the MSVC 14.44 x64 Developer Command Prompt. Both builds use NVCC. For CUDA or Studio builds, custom tool locations, and EOS tables, see the [build guide](docs/guides/Build.md).

## First run

Sod is a small one-dimensional shock tube. Two initially separated gas states produce a shock, contact surface and expanding wave, making it a useful first calculation.

Linux/WSL2:

```bash
export OMP_NUM_THREADS=4
./build/linux-core/bin/ARCH Sod simulation/Sod/Sod_beginner.par
```

In the same Windows Command Prompt, run:

```bat
call build\windows-core\bin\arch-env.cmd
set OMP_NUM_THREADS=4
build\windows-core\bin\ARCH.exe Sod simulation/Sod/Sod_beginner.par
```

`arch-env.cmd` supplies the runtime DLL paths selected during configuration. For CUDA, replace `windows-core` with `windows-core-with-cuda` in both paths.

`Sod` selects the compiled problem definition; the `.par` file supplies its parameters. `OMP_NUM_THREADS` controls CPU worker threads. To use a CUDA-enabled build, select its executable and change the existing `compute_backend` assignment in a copy of the input.

When the terminal prints `Simulation Done` with `Final Time: 1.50000e-01` (0.15 seconds of simulated time), the calculation is complete. Open `output/first_sod/` to find the log, field data (`*_plt_*.h5`) and restart checkpoints (`*_chk_*.h5`). This input uses 64 cells. Try `simulation/Sod/Sod.par` for the 128-cell example.

**Paths inside `.par` files resolve from the calculation's working directory, not the parameter file's directory.** Relative paths such as `output/first_sod` work on both systems. Adapt absolute Linux/WSL paths before using the same file on Windows; see [paths in Studio and parameter files](docs/guides/Studio.md#paths-on-linux-and-windows).

Continue with the [Simulation Case Guide](docs/guides/SimulationCase.md) to inspect output, adjust parameters and write `Setup`/`Init` for a new problem.

## Features and documentation

- One- to three-dimensional fluid dynamics, dynamic AMR and Cartesian, spherical and cylindrical coordinates.
- Ideal-gas and tabulated equations of state, thermal/viscous/species diffusion, nuclear reactions, and external/self gravity.
- CPU/OpenMP and CUDA execution, HDF5 output and compatible checkpoint restart.
- A desktop workbench for parameters, initial previews, builds, runs and output inspection.

The [feature list](docs/Features.md) describes supported combinations. Use the [reference](docs/Reference.md) for parameters and interfaces, and [validation](validation/README.md) for reference problems, numerical errors and convergence.

ARCH uses **CGS units**: length in cm, time in s, density in g/cm³, pressure and energy density in erg/cm³, specific internal energy in erg/g, temperature in K, and angles in rad. Inputs are not converted automatically. The [case guide](docs/guides/SimulationCase.md#units) explains units and output interpretation.

## ARCH Studio

Studio brings parameter editing, Configure/Build, initial-field and initial-AMR Preview, Run/Restart and read-only Plotfile viewing into one desktop workbench.

If Core runs on a cluster, a single desktop can visit your registered builds in turn. [GUI-only installation](docs/guides/Build.md#package-the-desktop) · [Connect and check the target](docs/guides/Studio.md#run-on-a-cluster)

![ARCH Studio displaying a two-dimensional Sedov density field with adaptive mesh structure](docs/guides/images/studio-overview.png)

*Inspect an evolved density field, display the adaptive mesh and query stored cell values. The [illustrated Studio guide](docs/guides/Studio.md) walks through configuration, preview and output inspection.*

To enable Studio in an existing Core build, follow [Build and launch the desktop](docs/guides/Build.md#build-and-launch-the-desktop). You can also [open the Sedov model and its parameter file directly](docs/guides/Studio.md#launch-with-a-model-and-parameter-file). Studio uses the selected executable and its CPU or CUDA capabilities.

## Extended models

For a tabulated equation of state (EOS), the [table guide](src/physics/eos/TabularEOS.md) lists the required fields and units. The [generated-network guide](src/physics/network/custom/README.md) explains how to create and register a reaction network. [User boundaries](docs/guides/UserBoundaries.md) covers fluid and potential boundary conditions.

## Repository map

| Directory | Contents |
| --- | --- |
| `include/`, `simulation/` | Public case headers, runnable problems and example inputs |
| `src/` | Shared physics/numerics, mesh, driver, CPU/CUDA execution and I/O |
| `studio/` | Desktop window, local Host service and workbench |
| `EOS_toolkit/` | EOS tables and preparation tools |
| `docs/` | User guides, reference and developer documentation |
| `validation/`, `tests/` | Scientific references and engineering regressions |
| `tools/`, `cmake/` | Build, validation and configuration utilities |

See the [source guide](src/README.md) and [contributor guide](docs/development/README.md) for implementation ownership. Use the [reporting guide](docs/guides/Reporting.md) for a build or numerical problem.

## Citation

For v1.4.4, cite Haonan Ye, Enjie Jiang and Yu Ding, *ARCH: Adaptive Reactive CUDA Hydrodynamics*, version 1.4.4 (2026-12-30). [GitHub release](https://github.com/Shiro-Akane/ARCH/releases/tag/v1.4.4) · [Release notes](docs/releases/V1.4.4.md) · [Zenodo DOI](https://doi.org/10.5281/zenodo.25780296)

If you used a different version, cite that version. The [citation guide](docs/zenodo/README.md) lists the version and series identifiers, and [CITATION.cff](CITATION.cff) provides the machine-readable reference.

## License

ARCH-owned code uses the [MIT License](LICENSE). Third-party scientific code and data retain their original terms; see the [third-party notices](THIRD_PARTY_NOTICES.md) and [license directory](LICENSES).
