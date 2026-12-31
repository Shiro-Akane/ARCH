# ARCH：自适应反应流 CUDA 流体力学

[English](README.md) · [文档入口](docs/README.zh-CN.md)

[![C++20](https://img.shields.io/badge/standard-C%2B%2B20-blue.svg)](docs/guides/Build.zh-CN.md)
[![Build](https://img.shields.io/badge/build-CMake-orange.svg)](docs/guides/Build.zh-CN.md)
[![CPU CI](https://github.com/Shiro-Akane/ARCH/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Shiro-Akane/ARCH/actions/workflows/ci.yml)
[![CUDA](https://img.shields.io/badge/CUDA-supported-success.svg)](docs/CudaBackendStatus.zh-CN.md)
[![ARCH code: MIT](https://img.shields.io/badge/ARCH_code-MIT-yellow.svg)](LICENSE)

ARCH 用于模拟可压缩流体运动、热传输和核反应。程序采用有限体积方法，并通过自适应网格细化（AMR）解析不断演化的流动结构。CPU 与 CUDA 共用物理和数学实现。

科学计算推荐使用 Linux，包括 WSL2 中的 Linux。原生 Windows 11 x64 也支持 CPU 和 CUDA。两种平台都可以从命令行运行算例，也可以使用可选的 Studio 桌面。已测试的配置见[平台支持](docs/releases/PlatformSupport.zh-CN.md)。

## 构建

第一次试用可以先编译 CPU 程序。下面的 Sod 算例用普通电脑就能运行，无需显卡或额外的物理数据表。选自己的操作系统，依次执行三条 CMake 命令：准备依赖库、生成构建文件、编译 ARCH。首次构建需要下载和编译部分依赖，时间会稍长。

新构建默认使用牛顿流体。试用 [一维 Cartesian SRHD](docs/Reference.zh-CN.md#切换流体模型) 时，在下面的克隆命令中选用 `--branch physics/srhd`，并在配置命令末尾加 `-DARCH_HYDRO_MODELS=BOTH`。只需 SRHD 时可参考[分段编译](docs/guides/Build.zh-CN.md#流体模型与分段编译)。本页的 Sod 算例需要牛顿求解器。

### Linux 或 WSL2

以 Ubuntu 24.04 为例，打开 Linux 终端，安装编译工具：

```bash
sudo apt-get update
sudo apt-get install --no-install-recommends build-essential cmake ninja-build git git-lfs libhdf5-dev
```

在准备存放源码的目录里执行下面的命令。如果已有源码，进入它的 `ARCH` 目录，从第一条 `cmake` 命令开始。

```bash
git clone --branch main --single-branch https://github.com/Shiro-Akane/ARCH.git
cd ARCH
cmake -DARCH_PROFILE=linux-core -P cmake/dependencies/Prepare.cmake
cmake --preset linux-core
cmake --build --preset linux-core
```

编译完成后，程序位于 `build/linux-core/bin/ARCH`。保留这个终端，接下来可以直接运行算例。

### 原生 Windows 11 x64

先安装 [Git for Windows](https://gitforwindows.org/) 和 [MSYS2](https://www.msys2.org/)。以下使用 MSYS2 的默认目录 `C:\msys64`。从开始菜单打开 **MSYS2 UCRT64**，执行 `pacman -Syu` 更新工具环境。如果更新提示关闭终端，重新打开 UCRT64，再执行一次更新。然后安装编译器和构建工具：

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-libgomp mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

接下来，在文件资源管理器中打开准备用来存放源码的本地文件夹，例如 `C:\src`。在地址栏输入 `cmd` 并按回车，就能在该目录打开 **Windows 命令提示符**。第一行让当前窗口使用刚装好的 UCRT64 工具。如果已有源码，先执行 `set` 设置 PATH，再进入已有的 `ARCH` 目录，从第一条 `cmake` 命令继续。

```bat
set "PATH=C:\msys64\ucrt64\bin;%PATH%"
git clone --branch main --single-branch https://github.com/Shiro-Akane/ARCH.git
cd ARCH
cmake -DARCH_PROFILE=windows-core -P cmake/dependencies/Prepare.cmake
cmake --preset windows-core
cmake --build --preset windows-core
```

编译完成后，程序位于 `build\windows-core\bin\ARCH.exe`。保留这个命令提示符窗口，首次运行的第一条命令会设置程序所需的动态库路径。

以后要使用 GPU，Linux 或 WSL2 选择 `linux-core-with-cuda`；原生 Windows 在 MSVC 14.44 x64 开发者命令提示符中选择 `windows-core-with-cuda`。两者都使用 CUDA 编译器 NVCC。CUDA、Studio、自定义工具位置及状态方程表的详细步骤见[构建指南](docs/guides/Build.zh-CN.md)。

## 首次运行

Sod 是一个小型一维激波管。两侧不同的初始气体状态产生激波、接触面和膨胀波，适合用于首次计算。

Linux／WSL2：

```bash
export OMP_NUM_THREADS=4
./build/linux-core/bin/ARCH Sod simulation/Sod/Sod_beginner.par
```

在刚才的 Windows 命令提示符里执行：

```bat
call build\windows-core\bin\arch-env.cmd
set OMP_NUM_THREADS=4
build\windows-core\bin\ARCH.exe Sod simulation/Sod/Sod_beginner.par
```

`arch-env.cmd` 设置配置时选定的运行库路径。使用 CUDA 构建时，将两处 `windows-core` 都换成 `windows-core-with-cuda`。

`Sod` 选择已编译的问题定义，`.par` 文件提供参数，`OMP_NUM_THREADS` 控制 CPU 工作线程数。使用 CUDA 构建时，选择相应的可执行程序，并在输入副本中修改已有的 `compute_backend` 赋值。

看到终端显示 `Simulation Done`，并出现 `Final Time: 1.50000e-01`（模拟时间 0.15 秒），就表示计算完成了。在 `output/first_sod/` 目录可以找到日志、保存流场的文件（`*_plt_*.h5`）和供续算使用的检查点（`*_chk_*.h5`）。本例使用 64 个单元；`simulation/Sod/Sod.par` 是 128 个单元的示例。

**`.par` 内的相对路径以计算工作目录为基准，不以参数文件所在目录为基准。** `output/first_sod` 等相对路径可供两平台共用。将 Linux／WSL 参数文件用于 Windows 前，需修改其中的绝对路径；详见 [Studio 和参数文件路径](docs/guides/Studio.zh-CN.md#paths-on-linux-and-windows)。

继续阅读[模拟算例指南](docs/guides/SimulationCase.zh-CN.md)，学习查看输出、调整参数和为新问题编写 `Setup`／`Init`。

## 功能与文档

- 一至三维流体力学、动态 AMR，以及笛卡尔、球和柱坐标。
- 理想气体与表格状态方程、热／黏性／组分扩散、核反应、外部引力及自引力。
- CPU/OpenMP 与 CUDA 执行、HDF5 输出和兼容检查点重启。
- 用于参数编辑、初态预览、构建、运行和结果查看的桌面工作台。

[功能清单](docs/Features.zh-CN.md)说明可用组合；[参考手册](docs/Reference.zh-CN.md)提供参数与接口；[验证](validation/README.zh-CN.md)介绍参考问题、数值误差和收敛结果。

ARCH 统一使用 **CGS 单位**：长度 cm、时间 s、密度 g/cm³、压力和能量密度 erg/cm³、比内能 erg/g、温度 K、角度 rad。输入不会自动换算单位。[算例指南](docs/guides/SimulationCase.zh-CN.md#单位)说明单位与输出的解释方法。

## ARCH Studio

Studio 将参数编辑、Configure/Build、初始场与初始 AMR 预览、Run/Restart 和只读 Plotfile 查看放在同一桌面工作台中。

Core 在集群上时，一套桌面即可轮流访问已登记的构建。[只安装 GUI](docs/guides/Build.zh-CN.md#package-the-desktop) · [连接并核对目标](docs/guides/Studio.zh-CN.md#在集群上运行)

![ARCH Studio 中的二维 Sedov 密度场和自适应网格结构](docs/guides/images/studio-overview.png)

*查看演化后的密度场、显示自适应网格，并查询实际存储的单元值。[图解 Studio 指南](docs/guides/Studio.zh-CN.md)介绍配置、预览和结果查看。*

按[构建并启动桌面](docs/guides/Build.zh-CN.md#build-and-launch-the-desktop)为已有的 Core 构建启用 Studio。也可以[直接打开 Sedov 模型和参数](docs/guides/Studio.zh-CN.md#指定模型与参数启动)。Studio 使用你选定的程序运行算例；能否使用 GPU 取决于该程序的构建配置。

## 扩展模型

使用表格状态方程（EOS）时，可在[表格说明](src/physics/eos/TabularEOS.zh-CN.md)查找所需字段和单位。[生成网络指南](src/physics/network/custom/README.md)说明如何建立和注册反应网络；[用户边界](docs/guides/UserBoundaries.zh-CN.md)介绍流体与势边界条件。

## 仓库结构

| 目录 | 内容 |
| --- | --- |
| `include/`、`simulation/` | 公共算例头文件、可运行问题和示例输入 |
| `src/` | 共用物理／数值方法、网格、driver、CPU/CUDA 执行与 I/O |
| `studio/` | 桌面窗口、本地 Host 服务和工作台 |
| `EOS_toolkit/` | EOS 表及准备工具 |
| `docs/` | 使用指南、参考和开发文档 |
| `validation/`、`tests/` | 科学参考与工程回归 |
| `tools/`、`cmake/` | 构建、验证和配置工具 |

实现职责见[源码导览](src/README.md)和[开发者指南](docs/development/README.md)。构建或数值问题可按[反馈指南](docs/guides/Reporting.zh-CN.md)整理。

## 引用

使用 v1.4.4 时，请引用 Haonan Ye、Enjie Jiang 和 Yu Ding，*ARCH: Adaptive Reactive CUDA Hydrodynamics*，版本 1.4.4（2026-12-30）。[GitHub 发布页](https://github.com/Shiro-Akane/ARCH/releases/tag/v1.4.4) · [更新日志](docs/releases/V1.4.4.zh-CN.md) · [Zenodo DOI](https://doi.org/10.5281/zenodo.25780296)

若计算使用其他版本，请引用对应版本。[引用指南](docs/zenodo/README.md)列出了单个版本与整个项目系列的标识，[CITATION.cff](CITATION.cff) 提供可直接导入引用工具的元数据。

## 许可

ARCH 自有代码采用 [MIT 许可](LICENSE)。第三方科学代码和数据保留各自条款，见[第三方说明](THIRD_PARTY_NOTICES.zh-CN.md)和[许可目录](LICENSES)。
