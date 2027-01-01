# Building ARCH

[中文](Build.zh-CN.md) · [Quick start](../../README.md#build) · [Studio](Studio.md)

Choose what you want to build: the command-line program, GPU support, or the Studio desktop. The table below gives the name to use for each combination. For a first CPU build, the [quick start](../../README.md#build) takes you from installing the tools to running Sod. Linux is recommended for scientific work. The [platform guide](../releases/PlatformSupport.md) lists the tested Windows configurations.

<a id="cpu-build"></a>
<a id="cuda-build"></a>
<a id="native-windows-cpu-and-cuda"></a>
## Choose a profile

Use the same profile name in the prepare, configure and build commands. Each writes to `build/<profile>/`, with executables under `bin/`.

| Contents | Linux / WSL2 | Windows 11 x64 |
| --- | --- | --- |
| CPU Core | `linux-core` | `windows-core` |
| CPU + CUDA Core | `linux-core-with-cuda` | `windows-core-with-cuda` |
| CPU Core + Studio | `linux-desktop` | `windows-desktop` |
| CPU + CUDA Core + Studio | `linux-desktop-with-cuda` | `windows-desktop-with-cuda` |

Core-only builds require neither Node nor objdump. Enabling Studio in the same build directory requires the desktop dependencies. Desktop profiles include the window and its tools by default; `with-cuda` adds CUDA to a program that also retains CPU execution. The [README](../../README.md#build) gives Core-only commands. To add Studio to an existing Core tree, use [the desktop section](#build-and-launch-the-desktop).

<a id="presets-and-build-options"></a>
All eight profiles use Release and Ninja. OpenMP and KLU are enabled and tests are off. CPU-only presets default to one job. CUDA profiles target the GPU visible during configuration and [schedule jobs according to available CPUs and memory](#parallel-compilation-and-memory). GNU profiles retain build-input evidence for later use in Studio. `cmake --list-presets` lists these and the direct-configuration presets described under [advanced configuration](#advanced-configuration).

## Tools and dependencies

| Component | Linux / WSL2 | Native Windows 11 x64 |
| --- | --- | --- |
| CPU compiler | C++20 GCC; manual builds can also select Clang | MSYS2 **UCRT64** GCC and its libgomp runtime |
| CUDA compiler | NVCC with a compatible GCC host | NVCC, MSVC 14.44 x64, Visual Studio C++ common tools and Windows SDK |
| Build tools | Git, Ninja, CMake 3.22+ for CPU or 3.25.2+ for CUDA | Native Git/Ninja; UCRT64 CMake for GCC or complete Kitware Windows CMake for MSVC |
| Required libraries | HDF5 C++/HL with zlib and OpenMP | The same libraries built for the selected compiler ABI |
| Shared headers / sparse CPU solver | HighFive 2.9.0 and KLU; SuiteSparse 7.13.0 provides the source fallback | The same versions, with separate GCC and MSVC library builds |
| CUDA runtime | CUDA Toolkit 12.0+ and compatible NVIDIA driver | Windows CUDA Toolkit and compatible NVIDIA driver |
| Sparse CUDA burning | Optional cuDSS **0.8**, matching the CUDA major version | cuDSS 0.8 import library/DLL and matching cuBLAS/cuBLASLt DLLs |
| Optional desktop | Native x64 Node 24+, npm, graphical session and Electron libraries | Native x64 Node 24+, npm and **GNU objdump** |
| Tests | Python 3.10+; NumPy and h5py for scientific checks | Native Python 3.10+; NumPy and h5py for scientific checks |

Preparation checks HDF5 by compiling and running a C++/HL/zlib probe. When an installation is unavailable, it builds HDF5 1.14.6 with zlib 1.3.1 in a compiler-specific prefix. HighFive and KLU retain their shared owner in [Dependencies.cmake](../../cmake/dependencies/Dependencies.cmake). `ARCH_ENABLE_OPENMP=OFF` disables CPU threading; `ARCH_ENABLE_KLU=OFF` removes the CPU sparse solver.

Tested combinations include Linux CUDA 12.3/GCC 12; Windows CPU GCC 16.2.0/CMake 4.4.4; and Windows CUDA 12.9.86 with MSVC 19.44.35229 (toolset 14.44), SDK 10.0.26100 and CMake 3.31.11. The Windows dependency builds use HDF5 1.14.6 and SuiteSparse 7.13.0. MSYS2 packages change with its rolling distribution.

### Linux / WSL2 installation

On Ubuntu 24.04:

```bash
sudo apt-get update
sudo apt-get install --no-install-recommends build-essential cmake ninja-build git git-lfs libhdf5-dev
```

For CUDA, install NVIDIA's Linux CUDA Toolkit and a compatible host compiler. The preparation script prefers GCC 12 when available; [custom paths](#custom-tools-and-offline-preparation) can select another supported installation. Under WSL2, install the GPU driver on Windows and follow [NVIDIA's WSL guide](https://docs.nvidia.com/cuda/wsl-user-guide/index.html) for the Linux toolkit.

### Windows CPU installation

Install [MSYS2](https://www.msys2.org/docs/installer/) at a short local path such as `C:/msys64`. In its **UCRT64** terminal:

```bash
pacman -Syu
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libgomp mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

If the update closes the terminal, reopen UCRT64 and repeat the update before installing the packages. With Git for Windows installed, use Command Prompt as in the [quick start](../../README.md#build). If you prefer **PowerShell**, select the UCRT64 tools in that window before running the same CMake commands:

```powershell
$env:Path = 'C:/msys64/ucrt64/bin;' + $env:Path
```

Preparation supplies matching HDF5; CMake supplies HighFive/KLU. For a different MSYS2 location, pass `-DARCH_UCRT_ROOT=C:/your/msys64/ucrt64` to preparation and put that directory's `bin` on PATH. Keep MSYS `usr/bin`, Anaconda libraries and other C++ runtimes out of this compiler environment.

### Windows CUDA installation

Install Visual Studio 2022 Build Tools with the C++ x64/x86 tools, **MSVC 14.44** and Windows SDK. Keep the VC common tools containing `VC/Auxiliary/Build/vcvarsall.bat`, which NVCC uses. Install a complete [Kitware Windows CMake](https://cmake.org/download/) distribution, native Ninja and the Windows CUDA Toolkit; MSVC resource tracking needs CMake's `cmcldeps.exe`.

Open an x64 **Developer Command Prompt** initialized for 14.44. For a custom installation, for example:

```bat
call "C:\Tools\VS2022\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -vcvars_ver=14.44
```

Make CMake, Ninja, Git and NVCC available in that terminal, then run the Windows CUDA profile. Preparation builds or selects MSVC-ABI HDF5. CMake configuration records the matching compiler, SDK and OpenMP runtime directories. GCC/UCRT64 libraries use a separate ABI and prefix.

MSVC 14.38 fails an existing NaN contract check. NVIDIA's [CUDA 12.9 compiler table](https://docs.nvidia.com/cuda/archive/12.9.1/cuda-installation-guide-microsoft-windows/index.html) lists the 193x family; the 14.44 configuration above is ARCH's separately tested combination. Select another toolkit/toolset only after checking compatibility, without `--allow-unsupported-compiler`.

ARCH uses `/openmp:llvm /openmp:experimental` on MSVC. CMake locates `libomp140.x86_64.dll` during configuration under the selected toolset's `Microsoft.VC143.OpenMP.LLVM` directory. This [Microsoft runtime](https://learn.microsoft.com/en-us/cpp/build/reference/openmp-enable-openmp-2-0-support?view=msvc-170) is nonredistributable and remains in the installed toolchain.

<a id="studio-deployment"></a>
## Where to build Studio and Core

| What you want to do | On the client | On the cluster |
| --- | --- | --- |
| Use the desktop only for SSH | Install a native x64 desktop package and system OpenSSH. Copy an existing package or [make one](#package-the-desktop). | A Linux Studio Host and a registered Core build. |
| Edit and compute locally | Build CPU Core and Studio together with `linux-desktop` or `windows-desktop`. For a local GPU, choose the corresponding `*-desktop-with-cuda` profile. The same desktop can also connect over SSH. | Required only when using SSH. |
| Provide a cluster installation | Package the Host on a workstation. | Provide the project’s Ninja build, scientific runtime libraries and Linux Node 24+. You can register a suitable existing Core. |

**Full local installation.** Install the [tools for your platform](#tools-and-dependencies), then start from the repository root. For a Linux or WSL2 CPU build, run the following commands.

```bash
cmake -DARCH_PROFILE=linux-desktop -P cmake/dependencies/Prepare.cmake
cmake --preset linux-desktop
cmake --build --preset linux-desktop --target arch-studio --parallel 1
build/linux-desktop/bin/arch-studio
```

On Windows, use PowerShell with UCRT64, Node and GNU objdump available.

```powershell
cmake -DARCH_PROFILE=windows-desktop -P cmake/dependencies/Prepare.cmake
cmake --preset windows-desktop
cmake --build --preset windows-desktop --target arch-studio --parallel 1
& .\build\windows-desktop\bin\arch-studio.cmd
```

If you already have a local Core build, you can [enable Studio in that build tree](#build-and-launch-the-desktop). For local GPU computing, follow the [full CUDA desktop commands for both platforms](#from-source-to-cuda-and-studio).

**Remote installation.** If the site already has a suitable ARCH executable and its original Ninja tree, keep their paths and register the build with the Host. For a first build, use `linux-core` or `linux-core-with-cuda` in the site-approved build environment. These commands build CPU Core.

```bash
cmake -DARCH_PROFILE=linux-core -P cmake/dependencies/Prepare.cmake
cmake --preset linux-core
cmake --build --preset linux-core --target ARCH --parallel 1
```

On the workstation, run `npm ci` in `studio/`, followed by `npm run ssh:package-host -- --workbench`. Deploy the complete contents of `.local/ssh-workbench/` to an approved site directory and configure the fixed SSH entry and registered project and build names. The remote Host uses Linux Node 24+ and needs no npm or Electron installation. For read-only queries, use `npm run ssh:package-host` instead. [Site deployment example](../../studio/desktop/README.md#inspect-an-existing-build-over-ssh) · [Connect and verify the target](Studio.md#run-on-a-cluster)

## From source to CUDA and Studio

With the [platform tools](#tools-and-dependencies) installed, run these four commands from the repository root.

Linux / WSL2:

```bash
cmake -DARCH_PROFILE=linux-desktop-with-cuda -P cmake/dependencies/Prepare.cmake
cmake --preset linux-desktop-with-cuda
cmake --build --preset linux-desktop-with-cuda
build/linux-desktop-with-cuda/bin/arch-studio
```

Windows, in an **MSVC 14.44 x64 Developer Command Prompt** with native Node 24+ and GNU objdump available:

```bat
cmake -DARCH_PROFILE=windows-desktop-with-cuda -P cmake/dependencies/Prepare.cmake
cmake --preset windows-desktop-with-cuda
cmake --build --preset windows-desktop-with-cuda
build\windows-desktop-with-cuda\bin\arch-studio.cmd
```

Studio opens an empty project-selection page. Select your project, its build and executable, then a registered model and `.par`; see the [illustrated guide](Studio.md). Both builds provide CPU and CUDA execution. The parameter file's `compute_backend = cpu`, `cuda` or `auto` chooses the backend at runtime.

| Step | What it does | When to repeat it |
| --- | --- | --- |
| Prepare | Selects native tools, validates an existing HDF5 C++/HL installation or builds matching HDF5, and records local choices | First setup or when changing tools/dependency locations |
| Configure | Reads the selected profile, supplies HighFive/KLU through the existing dependency setup and generates build instructions | After changing CMake options |
| Build | Compiles Core and, for a desktop profile, Studio and its native helpers | After source changes |
| Launch | Opens Studio; Core can also run directly from `bin/ARCH` or `bin/ARCH.exe` | Each session |

The initial preparation/configuration downloads dependencies when needed. Repeated builds reuse them. Build directories and compiler ABIs stay separate; source-checkout Studio dependencies also belong to their host OS.

## Run and select paths

Linux / WSL2, using the CPU profile:

```bash
export OMP_NUM_THREADS=4
build/linux-core/bin/ARCH Sod simulation/Sod/Sod_beginner.par
```

Windows Command Prompt; keep the initialized Developer environment for CUDA:

```bat
call build\windows-core\bin\arch-env.cmd
set OMP_NUM_THREADS=4
build\windows-core\bin\ARCH.exe Sod simulation/Sod/Sod_beginner.par
```

For CUDA, replace the profile in both paths with `linux-core-with-cuda` or `windows-core-with-cuda`, and edit the existing `compute_backend` assignment in a copy of the input. `cuda_device` selects the GPU ordinal. Core's `--check-run` and Studio's Run preparation show the selected backend and its reason; the Run log and `*_backend_plan.txt` record execution.

Windows configuration generates `bin/arch-env.cmd` from the selected dependency and compiler directories. Calling it sets the CLI environment and checks the required cuDSS DLLs when that provider is linked. Studio uses the same runtime data automatically.

**Relative paths inside `.par` resolve from the calculation's working directory, not the parameter file's directory.** Studio uses the project root; a CLI run uses the terminal's current directory. Prefer values such as `out_dir = output/first_sod`. `/mnt/c/src/ARCH` is a WSL path; native Windows uses `C:/src/ARCH`. Changing separators alone does not translate between them.

Save `.par` files as UTF-8. LF and CRLF are accepted. Windows executables carry a process-local UTF-8 manifest. Use short ASCII source/build paths for GNU LTO; ordinary local input/output paths support spaces and Unicode. UNC/network filesystems and arbitrary long paths are outside the tested configuration. Studio's project-relative fields use `/` on both platforms; see [Studio paths](Studio.md#paths-on-linux-and-windows).

## Studio desktop

<a id="linux-studio-desktop"></a>
Install native x64 Node **24+** with npm. Linux / WSL2 also needs a graphical session, WSLg when applicable, and Electron's system libraries. On Ubuntu 24.04:

```bash
sudo apt-get install --no-install-recommends libgtk-3-0t64 libnss3 libgbm1 libasound2t64 libx11-xcb1 libxkbcommon0 xterm util-linux
```

Run/Restart opens an independent terminal: `/usr/bin/xterm` with `/usr/bin/flock` on Linux, or the native Windows terminal. Editing and Preview can be used without an independent Run terminal.

Windows Studio needs GNU `objdump.exe` for build-input inspection. GCC/UCRT64 includes it; an MSVC/CUDA desktop can install only MSYS2's `mingw-w64-ucrt-x86_64-binutils`. This does not require building a GCC Core. The validated inspection format is GNU objdump; LLVM objdump and MSVC dumpbin are different interfaces. Use `ARCH_STUDIO_OBJDUMP` to select an absolute GNU objdump path if needed.

### Build and launch the desktop

To add Studio to an existing Core profile, enable the option in **that same tree**:

Linux / WSL2:

```bash
cmake -S . -B build/linux-core -DARCH_BUILD_STUDIO=ON
cmake --build build/linux-core --target arch-studio --parallel 1
build/linux-core/bin/arch-studio
```

Windows PowerShell, using the Core compiler environment:

```powershell
cmake -S . -B build/windows-core -DARCH_BUILD_STUDIO=ON
cmake --build build/windows-core --target arch-studio --parallel 1
& .\build\windows-core\bin\arch-studio.cmd
```

Use the existing `*-core-with-cuda` directory for a CUDA build. For Windows CUDA, start PowerShell from its initialized Developer terminal. `arch-studio` builds Core, assets, the locked Electron runtime and the two Windows helpers it needs. It reuses npm dependencies after ordinary source edits and repairs a removed `node_modules` directory. Windows invokes npm through Node, independently of PowerShell's `npm.ps1` policy.

The Core profiles retain GNU build-input evidence. Adding Studio to an arbitrary manual GNU tree also needs the [two evidence options](#advanced-configuration). Launch without arguments for the empty start page, or use the [model/configuration CLI options](Studio.md#launch-with-a-model-and-parameter-file).

### Windows tool configuration

The generated source launcher automatically selects `build/<profile>/studio/windows-tools.json`. This local file records CMake/Ninja/resource compiler, GNU objdump, native helpers, DLL paths and MSVC `INCLUDE`/`LIB`/`LIBPATH`. Required linked cuDSS DLLs are checked when opening a project. No project is opened or Core library checked by the empty start page.

For a custom setup or portable package, set `ARCH_STUDIO_WINDOWS_TOOLS_FILE` to that trusted local JSON file. An explicit `ARCH_STUDIO_WINDOWS_TOOLS` JSON value takes precedence. These settings belong to the launch environment, not the `.par` or workbench fields. Configured absolute machine paths stay outside portable packages.

### Package the desktop

If you already have an x64 package for the client’s OS, copy the entire platform directory in the table below and start its launcher. To make one, use the official Node 24+ distribution with its license on a packaging machine of the same OS and architecture. Run these commands from the repository root.

```text
cd studio
npm ci
npm run desktop:package
```

On Windows PowerShell, you can use `npm.cmd` for the two npm commands. This route builds only the GUI. The client running the package needs a graphical session, Electron system libraries and system OpenSSH. It can skip compiling the native Core entirely. [Desktop packaging and requirements](../../studio/desktop/README.md#package-layout)

If you built the full Studio with CMake, you can also produce a desktop package from that build tree.

```text
cmake --build build/linux-desktop-with-cuda --target arch-studio-package --parallel 1
```

On Windows, use `build/windows-desktop-with-cuda` from the matching compiler environment. Output is under `studio/.local/desktop-release/`:

| System | Directory | Entry |
| --- | --- | --- |
| Linux | `arch-studio-bin-linux-x64` | `arch-studio` |
| Windows | `arch-studio-bin-win32-x64` | `arch-studio-bin.exe` |

Keep the directory intact. It includes Electron, standalone Host Node, h5wasm and licenses. To build or run Core locally, supply the corresponding toolchain, runtime libraries and Run terminal. For local projects on Windows, select the tool configuration described above. Source launchers under a build's `bin/` instead use their checkout.

The packager reads Electron's exact version from `package.json` and checks the lockfile and installed package. `electron_config_cache` can select official checksum-matching cached archives. Preserve Node, Electron/Chromium and h5wasm/HDF5 licenses. Signing, installers and automatic updates are not configured.

## Custom tools and offline preparation

Pass tool or dependency choices to preparation, before `-P`, then configure normally. For example:

```bash
cmake -DARCH_PROFILE=linux-core-with-cuda \
  -DCMAKE_C_COMPILER=/usr/bin/gcc-12 -DCMAKE_CXX_COMPILER=/usr/bin/g++-12 \
  -DHDF5_ROOT=/opt/arch-deps -P cmake/dependencies/Prepare.cmake
cmake --preset linux-core-with-cuda
```

| Preparation option | Purpose |
| --- | --- |
| `CMAKE_C_COMPILER`, `CMAKE_CXX_COMPILER`, `CMAKE_CUDA_COMPILER` | Select a matching native toolchain; Linux NVCC uses the selected C++ host |
| `CMAKE_MAKE_PROGRAM`, `CMAKE_RC_COMPILER` | Select Ninja and the Windows resource compiler |
| `ARCH_UCRT_ROOT` | UCRT64 installation, default `C:/msys64/ucrt64` |
| `ARCH_STUDIO_NODE`, `ARCH_STUDIO_OBJDUMP` | Desktop runtime and Windows GNU PE inspector |
| `HDF5_ROOT`, `HDF5_DIR`, `KLU_DIR`, `CMAKE_PREFIX_PATH` | Reuse compatible installed dependencies |
| `CUDAToolkit_ROOT`, `CUDSS_ROOT` | Select CUDA and optional cuDSS installations |
| `ARCH_DEPENDENCY_ROOT` | Download, source and ABI-specific build cache; default `build/dependencies` |
| `ARCH_PREPARE_JOBS` | HDF5 dependency-build concurrency; default 2 |
| `ARCH_HDF5_SOURCE_DIR`, `ARCH_ZLIB_ARCHIVE` | Existing HDF5 1.14.6 source and pinned zlib 1.3.1 archive |
| `FETCHCONTENT_SOURCE_DIR_HIGHFIVE`, `FETCHCONTENT_SOURCE_DIR_SUITESPARSE` | Existing source trees for the normal CMake dependency owner |
| `ARCH_PREPARE_OFFLINE=ON` | Use existing dependency installations, sources and archives |

An explicit HDF5 prefix must pass the native C++/HL/zlib probe. Preparation writes `build/<profile>/prepared-toolchain.cmake`; regenerate it when selections change. A compiler/ABI change needs a fresh profile build directory. Offline preparation requires local HighFive and either installed KLU or local SuiteSparse; EOS tables are handled [separately](#offline-tables-and-lfs-bandwidth).

## cuDSS and sparse burning

cuDSS **0.8** is optional and is discovered when `ARCH_ENABLE_CUDSS=ON`. Select an installation with `CUDSS_ROOT`, containing `include/cudss.h` and its matching library; Windows also requires the import library, `bin/cudss64_0.dll`, and CUDA's cuBLAS/cuBLASLt DLLs. Configuration records these Windows DLLs in the shared runtime environment.

| Requested route | When cuDSS is unavailable |
| --- | --- |
| Ordinary CUDA hydrodynamics and compact DenseLU burning | Remain available |
| Sparse burning with explicit CUDA execution or explicit `cudss` solver | Rejected during Run preparation |
| Sparse burning with `compute_backend = auto` and automatic solver selection | Can select CPU KLU when its compiled route is available |

Core and Studio use the same Run checks and report the actual backend and selection reason. Keep KLU enabled for CPU sparse burning, and compile the needed network/EOS route; see [generated networks](../../validation/README.md#burning-and-networks). Linux loads vendor libraries only when a selected route needs them; unrelated Preview does not preload them.

For a distribution that promises cuDSS support, require it and run its four GPU checks with their existing numerical thresholds:

```bash
cmake --preset linux-core-with-cuda -DARCH_REQUIRE_CUDSS=ON -DBUILD_TESTING=ON
cmake --build build/linux-core-with-cuda --target arch-check-cudss --parallel 1
```

Use the corresponding Windows profile and directory on Windows. `ARCH_REQUIRE_CUDSS=ON` makes a missing provider a configuration error. `arch-check-cudss` builds and runs the checks; an unavailable GPU is a failed verification.

## Advanced configuration

### Hydrodynamics and staged compilation

The default `-DARCH_HYDRO_MODELS=NEWTONIAN` builds the existing CPU or CUDA solver. For a smaller SRHD CPU binary select `-DARCH_HYDRO_MODELS=SRHD -DARCH_ENABLE_CUDA=OFF`. Use `-DARCH_HYDRO_MODELS=BOTH` to switch with `hydro_model` at run time. Model names in CMake are case-sensitive. KLU and custom networks remain independent choices for Newtonian runs. SRHD burning currently uses DenseLU. Add `-DARCH_ENABLE_KLU=OFF` when configuring to skip the KLU build if you only need DenseLU. To add Newtonian SparseKLU later, configure the same directory with `-DARCH_HYDRO_MODELS=BOTH -DARCH_ENABLE_KLU=ON` and rebuild. The prepared presets explicitly enable KLU, so repeat any override when configuring with a preset.

Reconfigure the same build directory to add a missing solver. Build the ARCH target again before using the new selection. For instance, in a prepared Linux Core directory you can split compilation between sessions.

```bash
cmake -S . -B build/linux-core -DARCH_HYDRO_MODELS=NEWTONIAN
cmake --build build/linux-core --target arch_hydro_common --parallel 1
cmake --build build/linux-core --target ARCH --parallel 1
```

The optional `arch_hydro_common` step builds configuration, numerical, EOS and network libraries. Its numerical sources depend on the selected models. Newtonian builds include Poisson and multigrid routines. SRHD builds include the state views. `BOTH` includes both sets. This step leaves solver bindings, cases and the executable for the final command.

After changing the model selection, build `ARCH` to link the new executable. An older executable in the same directory still has its previous capabilities until you do. Rebuilding without reconfiguring keeps the cached model choice.

For repeated runs, keep the same compiled set of custom networks and choose a compatible network with `network_name` in the input. Changing the set compiled with `ARCH_CUSTOM_NETWORKS` updates a registry used by many translation units, including CUDA code. An empty list selects all networks discovered under `ARCH_CUSTOM_NETWORK_ROOT`. If you often alternate between two compiled sets, use a separate build directory for each to avoid rebuilding those files.

To add the second model later, reconfigure the same directory. For this CPU example, run from the source root with a local copy of the Helmholtz table.

```bash
cmake -S . -B build/linux-core -DARCH_HYDRO_MODELS=BOTH -DARCH_ENABLE_CUDA=OFF
cmake --build build/linux-core --target ARCH --parallel 1
input=simulation/BurnGradient/ModelSwitch.par
build/linux-core/bin/ARCH --check-run BurnGradient --config-stdin < "$input"
sed 's/^hydro_model = newtonian$/hydro_model = srhd/' "$input" |
  build/linux-core/bin/ARCH --check-run BurnGradient --config-stdin
```

The two checks report `rkl2` and `sr_heat_rk2`. They create no run output. See the [switching example](../Reference.md#switching-fluid-models) for the physical assumptions and the fresh-start requirement. To use a GPU, prepare the corresponding CUDA preset in a separate toolchain directory. With CUDA enabled, the default `ARCH_ENABLE_SRHD_CUDA=ON` adds the SRHD device solver only when the set includes SRHD. For a CUDA build with device support for Newtonian runs and CPU support for SRHD, choose `BOTH` and set `-DARCH_ENABLE_SRHD_CUDA=OFF`. An SRHD-only CPU build uses `-DARCH_ENABLE_CUDA=OFF`.

For example, after preparing `linux-core-with-cuda`, you can compile just the SRHD device objects now and finish the executable later.

```bash
cmake --preset linux-core-with-cuda -DARCH_HYDRO_MODELS=SRHD -DARCH_ENABLE_SRHD_CUDA=ON
cmake --build build/linux-core-with-cuda --target arch_cuda_srhd
cmake --build build/linux-core-with-cuda --target ARCH
```

The middle step is optional. It compiles the two CUDA units, three host adapters and the required EOS support objects. Confirm the linked executable with `--list-cases` and `--check-run`. Adding SRHD to an existing Newtonian CUDA build uses the same commands with `BOTH` and the original build directory. Switching to a different compiler, SDK or backend requires its own prepared directory. On Windows use the Windows preset and run the matching `ARCH.exe`.

If preflight reports `HYDRO_MODEL_NOT_COMPILED` or `CASE_NOT_COMPILED`, follow the rebuild hint in the same directory, or choose a case for an installed model from `--list-cases`. For `UNKNOWN_CASE`, check the registration key. For example, the directory `GaussianPulse` registers `Gaussian`. Resolve `CASE_HYDRO_MODEL_CONFLICT` first. Rebuilding cannot give `Sod` an SRHD initial state. To run the Newtonian comparison with `SrWave`, choose `BOTH` so that the case and the Newtonian solver are present together.

For an audit, add `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` at configure time and run `python validation/srhd/build_graph.py build/linux-core-with-cuda SRHD --srhd-cuda` on the completed Ninja build. Pass the actual model set, and omit `--srhd-cuda` if that device solver should be absent.

### Manual configuration

The preparation profiles are conveniences around the same CMake project. A manually managed environment can configure it directly, for example:

```bash
cmake -S . -B build/custom -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DARCH_ENABLE_CUDA=OFF -DCMAKE_PREFIX_PATH=/opt/arch-deps \
  -DARCH_RUNTIME_OUTPUT_DIRECTORY="$PWD/build/custom/bin"
cmake --build build/custom --target ARCH --parallel 1
```

Select matching C/C++ compilers on the first configure. On Windows CPU, set `CMAKE_C_COMPILER`, `CMAKE_CXX_COMPILER` and `CMAKE_RC_COMPILER` to UCRT64 `gcc.exe`, `g++.exe` and `windres.exe`. For Windows CUDA, use `cl.exe`, SDK `rc.exe` and NVCC from the initialized MSVC 14.44 terminal, enable `ARCH_ENABLE_CUDA=ON`, and supply MSVC-ABI dependencies. `ARCH_RUNTIME_OUTPUT_DIRECTORY` controls the executable location; its direct-CMake default is the source tree's `bin/`.

To add Studio with build-input evidence to a manual GNU tree:

```text
cmake -S . -B build/custom -DARCH_BUILD_STUDIO=ON -DARCH_EMIT_LINK_DEPENDENCIES=ON -DARCH_RETAIN_LTO_LINK_INPUTS=ON
cmake --build build/custom --target arch-studio --parallel 1
```

These options retain linker/LTO inputs for freshness checks without changing IPO or floating-point settings. MSVC builds use their existing evidence path and do not enable the GNU LTO option. Explicit user settings remain in the cache.

The direct presets `cpu-release`, `cuda-release`, `studio-cpu-release` and `cuda-debug` remain available for manually prepared environments, using `build-cpu`, `build-cuda`, `build-studio-cpu` and `build-cuda-debug`. They do not run dependency preparation; `cuda-debug` enables tests. To tune the prepared profiles, add ordinary CMake `-D` options to configuration, or use `CMakeUserPresets.json` for local choices.

## Source archives and EOS tables

Sod uses IdealGas and requires no EOS table. Helmholtz and tabular EOS cases need the corresponding files under `EOS_toolkit/tables/`. Files beginning with `version https://git-lfs.github.com/spec/v1` are Git LFS pointers rather than table data.

In a Git checkout, request only the needed tables. The full Runtime installation includes these three:

```bash
git lfs pull --include="EOS_toolkit/tables/helmholtz/helm_table.dat,EOS_toolkit/tables/baryon/eos2.tab,EOS_toolkit/tables/baryon/eos4.tab" --exclude=""
```

This Git command is the same in PowerShell. Check each table's size and SHA-256 against the selected revision's pointer (`git show HEAD:EOS_toolkit/tables/helmholtz/helm_table.dat`) and retain its [attribution](../../THIRD_PARTY_NOTICES.md).

A source ZIP/tar has no Git metadata. Copy verified tables from the same tag/commit, or obtain them through a temporary checkout. Replace `YOUR_RELEASE_TAG_OR_COMMIT` with the archive's version.

Linux / WSL2:

```bash
git clone --no-checkout https://github.com/Shiro-Akane/ARCH.git ../ARCH-tables
GIT_LFS_SKIP_SMUDGE=1 git -C ../ARCH-tables checkout --detach YOUR_RELEASE_TAG_OR_COMMIT
git -C ../ARCH-tables lfs pull --include="EOS_toolkit/tables/helmholtz/helm_table.dat" --exclude=""
cp ../ARCH-tables/EOS_toolkit/tables/helmholtz/helm_table.dat EOS_toolkit/tables/helmholtz/
```

Windows PowerShell:

```powershell
git clone --no-checkout https://github.com/Shiro-Akane/ARCH.git ../ARCH-tables
$env:GIT_LFS_SKIP_SMUDGE = '1'
git -C ../ARCH-tables checkout --detach YOUR_RELEASE_TAG_OR_COMMIT
Remove-Item Env:GIT_LFS_SKIP_SMUDGE
git -C ../ARCH-tables lfs pull --include="EOS_toolkit/tables/helmholtz/helm_table.dat" --exclude=""
Copy-Item ../ARCH-tables/EOS_toolkit/tables/helmholtz/helm_table.dat EOS_toolkit/tables/helmholtz/
```

Select the baryon table paths in the same way when needed. The temporary checkout may be removed after copying.

## Offline tables and LFS bandwidth

Keep verified table copies outside build/output directories and the Git LFS cache. When the required LFS objects are already local, `git lfs checkout <path>` materializes them without downloading. To disable automatic downloads for this repository and its linked worktrees:

```bash
git config --local filter.lfs.smudge 'git-lfs smudge --skip -- %f'
git config --local filter.lfs.process 'git-lfs filter-process --skip'
git lfs checkout EOS_toolkit/tables/helmholtz/helm_table.dat
```

These commands also work in PowerShell. Download missing objects with the scoped `git lfs pull --include=... --exclude=""` command above.

## Install a runtime package

After building the selected profile, materialize all three EOS tables listed above, then install the Runtime component. Use a fresh prefix after changing models to avoid retaining old examples. The commands below run a case from NEWTONIAN or BOTH. For SRHD alone, replace `Sod simulation/Sod/Sod_beginner.par` in the last line with `SrWave simulation/SrWave/SrWave.par`.

Linux / WSL2:

```bash
cmake --install build/linux-core --prefix "$PWD/arch-install" --component Runtime
cd arch-install/share/arch
../../bin/ARCH Sod simulation/Sod/Sod_beginner.par
```

Windows Command Prompt:

```bat
call build\windows-core\bin\arch-env.cmd
cmake --install build/windows-core --prefix "%CD%/arch-install" --component Runtime
cd arch-install\share\arch
..\..\bin\ARCH.exe Sod simulation/Sod/Sod_beginner.par
```

Use the CUDA build directory for that backend. The installation includes ARCH, sample inputs, EOS tables, licenses and Windows helpers. Keep the selected HDF5, OpenMP and CUDA/cuDSS runtime libraries available. Relative input paths continue to use the launch working directory.

## Parallel compilation and memory

**Keep the default `AUTO` for a new CUDA build.** After preparing dependencies, use the same two commands. On native Windows, substitute `windows-core-with-cuda`. The direct `cuda-release` and `cuda-debug` presets and CUDA desktop presets use the same scheduling policy.

```sh
cmake --preset linux-core-with-cuda
cmake --build --preset linux-core-with-cuda
```

Look for `[BUILD] CUDA scheduling` in the configure output. With `heavy=1, regular=1`, Ninja can compile a large network alongside a smaller hydro or host unit. Generated and custom CUDA routes, CUDA tests, precompiled headers and links use the heavy pool. The backend archive must finish before driver compilation and the application waits for the driver archives. Scheduling preserves the EOS, flux families, networks, physics options and compiler settings.

CMake samples available logical CPUs and host memory at configure time. On Linux and WSL it uses process affinity and `MemAvailable`, constrained by visible cgroup v2 CPU quotas and memory headroom. AUTO reserves 2,048 MiB, allocates pairs of heavy and regular jobs at 2,048 and 1,536 MiB each, then adds one more regular job if resources permit. Unknown resources, fewer than two CPUs or less than 5,632 MiB available select one shared slot for compilation and linking. Reconfigure to refresh the estimate. Pool sizes stay fixed during the build and other programs can still consume RAM.

**For an 8 GiB WSL2 guest** with 16 logical CPUs, about 6.5 GiB available at configuration and a single SM86 target, keep AUTO's one heavy and one regular slot. Use `--parallel 1` to leave more headroom for other programs. If you originally configured with `cmake -S . -B build-cuda`, run `cmake -S . -B build-cuda -DARCH_CUDA_HEAVY_COMPILE_JOBS=AUTO` once to keep your compiler, GPU target and dependency selections.

The table gives the minimum budgets for selected pairs, including the 2 GiB reserve. Each slot admits one concurrent Ninja command. ARCH keeps the existing NVCC options. The compiler and linker control their own internal threads. The logical CPU count caps scheduled work. Physical cores, memory bandwidth and the longest translation unit also affect elapsed time.

| Available logical CPUs | Available memory | Heavy slots | Regular slots |
| ---: | ---: | ---: | ---: |
| 2 | 5.5 GiB | 1 | 1 |
| 4 | 9 GiB | 2 | 2 |
| 6 | 12.5 GiB | 3 | 3 |
| 8 | 16 GiB | 4 | 4 |
| 12 | 23 GiB | 6 | 6 |
| 16 | 30 GiB | 8 | 8 |

| Adjustment | Command |
| --- | --- |
| Switch an older tree with a cached `1` to AUTO or restore automatic selection | `cmake --preset linux-core-with-cuda -DARCH_CUDA_HEAVY_COMPILE_JOBS=AUTO` |
| Limit this build to two jobs overall | `cmake --build --preset linux-core-with-cuda --parallel 2` |
| Resume serially under memory pressure | `cmake --build --preset linux-core-with-cuda --parallel 1` |
| After measuring sufficient headroom, allow two shared CUDA jobs | `cmake --preset linux-core-with-cuda -DARCH_CUDA_HEAVY_COMPILE_JOBS=2`, then build |

A positive integer stays in the build tree. It places the CUDA backend and dispatch compiles in one pool of that depth. Independent host compiles may use the remaining budget. An explicit `2` can overlap two large networks. To cap all jobs use `--parallel N` or `CMAKE_BUILD_PARALLEL_LEVEL`. A global limit cannot enlarge a pool. Limits supplied by Studio or site scripts still apply. With other generators use `--parallel N` directly. `ARCH_PREPARE_JOBS` separately controls dependency preparation.

You can also build the backend library first and resume the application later in the same directory. The second command reuses up-to-date objects and runs the remaining compiles and final link one job at a time.

```sh
cmake --build --preset linux-core-with-cuda --target arch_cuda_backend
cmake --build --preset linux-core-with-cuda --target ARCH --parallel 1
```

On Linux and WSL2, the memory guard can stop the automatic build under sustained memory pressure.

```bash
/usr/bin/python3 tools/run_memory_guarded.py --min-available-mib 2048 \
  --max-swap-growth-mib 0 --pressure-guard -- \
  cmake --build build/linux-core-with-cuda --target ARCH
```

Check the available column of `free -h` inside WSL. Available memory includes reclaimable file cache. After heavy file I/O even a small swap increase can trigger a zero-growth guard while available memory is still high. GPU memory cannot replace host RAM during compilation. Multiple GPU architectures, large custom networks and compiler versions can change peak demand. After a guard stop, free memory and resume in the same directory with `--parallel 1`. Measure through the final LTO link before raising concurrency. The minimum headroom above the guard floor should cover another heavy job under the same configuration.

The guard checks available RAM, swap growth and Linux PSI full-stall counters. The example stops at less than 2 GiB available RAM, any increase in swap use, or 20% memory / 50% I/O full-stall sustained for 10 seconds. It needs `/proc`, PSI, Python `os.pidfd_open`/`signal.pidfd_send_signal` and Linux child-subreaper support. `--log <new-file>` before `--` saves measurements. `Ctrl+C` stops the build's owned descendants.

On native Windows, use the conservative job limits and monitor available RAM in Task Manager; the Linux guard does not run there. Increase parallelism only after measuring headroom. Under WSL, `free -h` shows the memory available to Linux, which can be smaller than installed system RAM.

## Optimization, compilers and target GPUs

Release uses the toolchain's optimization defaults and enables LTO/IPO when supported. To select a host instruction set and optimization level for GCC and NVCC, pass the options for each language at configure time. Each value replaces that language's Release flags, so include `-DNDEBUG` to retain the usual Release assertion setting.

```sh
cmake --preset cuda-release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O2 -march=x86-64-v2 -DNDEBUG" \
  -DCMAKE_CUDA_FLAGS_RELEASE="-O1 -Xcompiler=-march=x86-64-v2 -DNDEBUG"
```

The shared floating-point settings preserve finite checks, explicit operation order and CUDA subnormals. They disable fast-math and implicit contraction. MSVC uses `/fp:strict`.

`CMAKE_CUDA_ARCHITECTURES=native` targets the GPU visible during configuration. For another machine, provide a supported image list such as `-DCMAKE_CUDA_ARCHITECTURES="80;86;90"`. ARCH uses the same list for startup checks. More images take longer to compile.

CMake uses `ccache` when available. A warm cache can shorten repeated builds; edits to widely included headers still affect many translation units.

## Build output

Configuration reports the selected backend, optimization and libraries. To see detailed dependency messages, append `--log-level=VERBOSE` or set `ARCH_VERBOSE_BUILD=ON`. To see compiler/linker commands, run `cmake --build <build-directory> --verbose`. Debug controls compilation settings, not log verbosity.

## Build tests only when you need them

Set `BUILD_TESTING=ON` to register test targets. CTest executes them after they have been built. A focused example, on either OS, is:

```bash
cmake -S . -B build/linux-core -DBUILD_TESTING=ON
cmake --build build/linux-core --target arch_boundary_plan --parallel 1
ctest --test-dir build/linux-core -R '^boundary_plan$' --output-on-failure
```

Replace `build/linux-core` with the selected Windows build directory and keep its compiler environment. Provide `-DPython3_EXECUTABLE=<absolute-path>` when selecting a specific Python. Scientific Python checks need NumPy and h5py. CUDA-enabled test builds add NVCC work; `--target ARCH` builds the application without the standalone tests.

Linux tooling checks additionally use `mold`, `shellcheck` and a Python with pidfd support. On Ubuntu 24.04:

```bash
sudo apt-get install --no-install-recommends python3-numpy python3-h5py mold shellcheck
python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
```

Use [Tests](../../tests/README.md) for target names and platform groups, and [Validation](../../validation/README.md) for scientific reproduction. Case-specific `physical_boundary.cpp` and `gravity_boundary.cpp` compile alongside their registered case; see [user boundaries](UserBoundaries.md).

## Troubleshooting

| Symptom | Check |
| --- | --- |
| CMake selects another compiler/library | Start a fresh build directory with explicit compiler paths and the matching HDF5/KLU prefix |
| Windows command-chain or resource compilation failure | Keep native backslashes in `ComSpec`, `.EXE` in `PATHEXT`, and the selected `rc.exe`/`windres.exe` on PATH |
| MSVC resource dependency error | Use complete Kitware CMake, including `cmcldeps.exe` |
| Missing Windows DLL | Call the selected build's `arch-env.cmd` for CLI use, or regenerate the Studio tool configuration after moving dependencies |
| GNU LTO fails in a Unicode build path | Move source/build/retained temporary directories to a short ASCII path |
| Electron fails to open on Linux | Check the graphical session/WSLg, `DISPLAY`, and missing entries in `ldd studio/node_modules/electron/dist/electron` |
| Windows Run cannot open a terminal | Check the native terminal; a custom Windows Terminal alias can be set through the trusted tool configuration |
| MSVC exhausts available memory while linking a CUDA build | Finish other heavy targets first, then use `--parallel 1`. MSVC can still use several threads inside `link.exe` with `/LTCG`. For this build only, you can add [`/CGTHREADS:1`](https://learn.microsoft.com/en-us/cpp/build/reference/cgthreads-compiler-threads?view=msvc-170) through the [LINK environment variable](https://learn.microsoft.com/en-us/cpp/build/reference/linking?view=msvc-170#link-environment-variables) in a temporary build shell. Keep any existing flags. Ensure sufficient available RAM and commit headroom even with one thread. See the [Windows measurements](../development/SrhdIntegrationAcceptance.zh-CN.md#windows-链接内存与编译诊断). |
| Switching Windows compilers causes repeated KLU builds or changed Studio inputs | If you set `FETCHCONTENT_SOURCE_DIR_SUITESPARSE`, use a separate extracted source tree for each of UCRT64 and MSVC. The two configurations write different versions of `SuiteSparse_config.h`. You can share the downloaded archive. Prepare the dependencies again, then configure and build the affected profile. |
| Windows UCRT64 CPU Build succeeds but Preview reports `Required recorded dependency evidence is missing` | For a tree created on the command line, select the same model in Studio and run **Configure**, then **Build**. Configure requests CMake File API records. If Preview remains unavailable, inspect the toolchain, runtime and linker inputs in the Build diagnostics. |
| Studio reports build freshness unknown | Full dependency coverage is unavailable for some toolchains, including MSVC/CUDA; keep the explicit build selection and inspect Build diagnostics |
| Preview exceeds a resource limit | Reduce preview sampling or initial AMR size; Windows uses a 1024 MiB committed-memory limit and user CPU time, while Linux uses address-space and process CPU limits |
| EOS table contains a short Git LFS pointer | Materialize the matching Git LFS table before using that EOS |

The UCRT64/GCC 16.2.0 Plotfile test entry has a compiler-specific IPO workaround in CMake; production targets retain IPO. EOS input parsing also follows the host library's representable range: MSVC rejects tested literals below binary64 range such as `1e-500`, while the Linux extractor accepts signed zero. Use the supplied canonical tables and representable values.
