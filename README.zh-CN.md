# ARCH：自适应反应流 CUDA 流体力学

[English](README.md) · [文档入口](docs/README.zh-CN.md)

[![C++20](https://img.shields.io/badge/standard-C%2B%2B20-blue.svg)](docs/guides/Build.zh-CN.md)
[![Build](https://img.shields.io/badge/build-CMake-orange.svg)](docs/guides/Build.zh-CN.md)
[![CPU CI](https://github.com/Shiro-Akane/ARCH/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Shiro-Akane/ARCH/actions/workflows/ci.yml)
[![CUDA](https://img.shields.io/badge/CUDA-supported-success.svg)](docs/CudaBackendStatus.zh-CN.md)
[![ARCH code: MIT](https://img.shields.io/badge/ARCH_code-MIT-yellow.svg)](LICENSE)

ARCH 用于模拟可压缩流体运动、热传输和核反应。程序采用有限体积方法，并通过自适应网格细化（AMR）解析不断演化的流动结构。CPU 与 CUDA 共用物理和数学实现。

**推荐使用 Linux**，包括 WSL2 中的 Linux。原生 Windows 11 x64 同样支持 CPU／CUDA 命令行程序和完整 Studio 工作流程，但可能仍有平台相关的不稳定性和缺陷。已测试配置与限制见[平台支持](docs/releases/PlatformSupport.zh-CN.md)。**科学计算不依赖 Studio。**

## 功能与文档

- 一至三维流体力学、动态 AMR，以及笛卡尔、球和柱坐标。
- 理想气体与表格状态方程、热／黏性／组分扩散、核反应、外部引力及自引力。
- CPU/OpenMP 与 CUDA 执行、HDF5 输出和兼容检查点重启。
- 用于参数编辑、初态预览、构建、运行和结果查看的桌面工作台。

[功能清单](docs/Features.zh-CN.md)说明可用组合；[参考手册](docs/Reference.zh-CN.md)提供参数与接口；[验证](validation/README.zh-CN.md)介绍参考问题、数值误差和收敛结果。

ARCH 统一使用 **CGS 单位**：长度 cm、时间 s、密度 g/cm³、压力和能量密度 erg/cm³、比内能 erg/g、温度 K、角度 rad。输入不会自动换算单位。[算例指南](docs/guides/SimulationCase.zh-CN.md#单位)说明单位与输出的解释方法。

## 构建

```bash
git clone --branch main --single-branch https://github.com/Shiro-Akane/ARCH.git
cd ARCH
```

从仓库根目录执行以下三步即可构建 Linux／WSL2 的 CPU 程序。平台工具、Windows 编译器环境和 CUDA 配置见[构建指南](docs/guides/Build.zh-CN.md#tools-and-dependencies)。

```bash
cmake -DARCH_PROFILE=linux-core -P cmake/dependencies/Prepare.cmake
cmake --preset linux-core
cmake --build --preset linux-core
```

Windows CPU 在 UCRT64 工具环境中将三处 profile 换为 `windows-core`。CPU 和 CUDA 共用的构建使用 `linux-core-with-cuda` 或 `windows-core-with-cuda`。可在[构建配置表](docs/guides/Build.zh-CN.md#choose-a-profile)选择带桌面的组合。首次运行的 Sod 使用理想气体。Helmholtz 算例所需数据见 [EOS 表](docs/guides/Build.zh-CN.md#source-archives-and-eos-tables)。

## 首次运行

Sod 是一个小型一维激波管。两侧不同的初始气体状态产生激波、接触面和膨胀波，适合用于首次计算。

Linux／WSL2：

```bash
export OMP_NUM_THREADS=4
./build/linux-core/bin/ARCH Sod simulation/Sod/Sod_beginner.par
```

Windows Command Prompt；CUDA 构建使用已初始化的 Developer 终端：

```bat
call build\windows-core\bin\arch-env.cmd
set OMP_NUM_THREADS=4
build\windows-core\bin\ARCH.exe Sod simulation/Sod/Sod_beginner.par
```

`arch-env.cmd` 设置配置时选定的运行库路径。使用 CUDA 构建时，将两处 `windows-core` 都换成 `windows-core-with-cuda`。

`Sod` 选择已编译的问题定义，`.par` 文件提供参数，`OMP_NUM_THREADS` 控制 CPU 工作线程数。使用 CUDA 构建时，选择相应执行物，并在输入副本中修改已有的 `compute_backend` 赋值。

程序打印时间步诊断，在 `output/first_sod/` 写入日志、场输出 Plotfile（`*_plt_*.h5`）和重启检查点（`*_chk_*.h5`）。入门输入使用 64 个单元，`simulation/Sod/Sod.par` 提供 128 单元示例。

**`.par` 内的相对路径以计算工作目录为基准，不以参数文件所在目录为基准。** `output/first_sod` 等相对路径可供两平台共用。将 Linux／WSL 参数文件用于 Windows 前，需修改其中的绝对路径；详见 [Studio 和参数文件路径](docs/guides/Studio.zh-CN.md#paths-on-linux-and-windows)。

继续阅读[模拟算例指南](docs/guides/SimulationCase.zh-CN.md)，学习查看输出、调整参数和为新问题编写 `Setup`／`Init`。

## ARCH Studio

Studio 将参数编辑、Configure/Build、初始场与初始 AMR 预览、Run/Restart 和只读 Plotfile 查看放在同一桌面工作台中。

![ARCH Studio 中的二维 Sedov 密度场和自适应网格结构](docs/guides/images/studio-overview.png)

*查看演化后的密度场、显示自适应网格，并查询实际存储的单元值。[图解 Studio 指南](docs/guides/Studio.zh-CN.md)介绍配置、预览和结果查看。*

按[构建并启动桌面](docs/guides/Build.zh-CN.md#build-and-launch-the-desktop)为已有的 Core 构建启用 Studio。也可以[直接打开 Sedov 模型和参数](docs/guides/Studio.zh-CN.md#指定模型与参数启动)。Studio 复用选中的执行物及其 CPU／CUDA 能力。

## 扩展模型

表格 EOS 使用明确的[数据契约](src/physics/eos/TabularEOS.zh-CN.md)。[生成网络指南](src/physics/network/custom/README.md)说明如何建立和注册反应网络；[用户边界](docs/guides/UserBoundaries.zh-CN.md)介绍流体与势边界条件。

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

使用 v1.4.1 时，请引用 Haonan Ye、Enjie Jiang 和 Yu Ding，*ARCH: Adaptive Reactive CUDA Hydrodynamics*，版本 1.4.1，2026-11-02，[GitHub release](https://github.com/Shiro-Akane/ARCH/releases/tag/v1.4.1)。

[CITATION.cff](CITATION.cff) 提供机器可读元数据。系列 DOI 为 [10.5281/zenodo.23503924](https://doi.org/10.5281/zenodo.23503924)，v1.3.0 的版本 DOI 为 [10.5281/zenodo.23503925](https://doi.org/10.5281/zenodo.23503925)。v1.4.1 尚未发布对应的 Zenodo 版本。请引用实际计算所用版本，详见[引用指南](docs/zenodo/README.md)。

## 许可

ARCH 自有代码采用 [MIT 许可](LICENSE)。第三方科学代码和数据保留各自条款，见[第三方说明](THIRD_PARTY_NOTICES.zh-CN.md)和[许可目录](LICENSES)。
