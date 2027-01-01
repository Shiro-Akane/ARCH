# 第 9 步　构建选择、安装与平台验收

[实施计划](SrhdImplementationPlan.zh-CN.md)的第 9 步核对用户拿到的程序。物理范围沿用[模型切换](SrhdSwitchAcceptance.zh-CN.md)与[设备验收](SrhdCudaAcceptance.zh-CN.md)。[构建指南](../guides/Build.zh-CN.md#流体模型与分段编译)面向使用者，下面说明如何判断构建和安装结果。

## 从源码到实际入口

1. [模型选择](../../cmake/project/HydroModels.cmake)只创建所选求解器。初次构建缺省为 NEWTONIAN。更换集合后重新构建 ARCH。仅更新缓存或只编完分段目标，磁盘上的旧程序仍回答自己的能力。
2. [内置算例表](../../cmake/project/HydroCases.cmake)记录注册名、源文件及初态类型。按目录选择源码，同时保留边界辅助文件。表只生成一份私有诊断清单。[模型策略](../../src/core/policy/HydroModel.cpp)消费该清单，不新增静态注册。实际可用算例以程序的 `--list-cases` 为准。
3. [输入](../../src/core/config/ConfigurationInput.h)先区分未知名称、缺少编译支持和不适用的初态。[预检](../../src/driver/dispatch/ExecutionPreflight.cpp)再核对材料、模块和设备。[配置 API](../../src/api/configuration/Configuration.cpp)分别公开每种模型的编入状态和 `srhdCudaAvailable`。后者只表示链接了 SRHD 设备实现。能否在当前机器执行仍须查询生效计划。
4. [公开注册接口](../../include/)继续接受用户算例。未列入内置表的算例保留在牛顿和双模型程序中。只有已适配静止系物质、速度及能量含义的算例可以进入 SRHD。自定义网络仍独立选择。SRHD 本阶段的恒星反应只接受 aprox13。

| 报告 | 使用者下一步 |
|---|---|
| `UNKNOWN_CASE` | 核对注册名。目录 GaussianPulse 的注册名是 Gaussian |
| `CASE_NOT_COMPILED` 或 `HYDRO_MODEL_NOT_COMPILED` | 按英文提示在原目录补编所需模型，或选用已有模型与算例 |
| `CASE_HYDRO_MODEL_CONFLICT` | 选择适配该初态的方程或另选初态。重新编译不能改变初态定义 |

## Linux 构建与安装检查

WSL Ubuntu、GCC 12、Release、Ninja。CUDA 12.3、SM 86。按[设备验收的环境](SrhdCudaAcceptance.zh-CN.md#构建成本与按需选择)复用已有目录。仅 SRHD 的 CPU 项关闭 KLU。下表是本次增编后的实际目标，每一格按所选模型查编译命令、设备单元、注册集合和配置能力。小范围 CTest 只计本次选择的接口测试。含牛顿模型的目录还需显式构建 `arch_execution_preflight_limits`。首次仅构建 ARCH 时一个目录因缺失该测试程序失败，补齐相应的四个目录后重新执行。

| 后端 | 编译集合 | 注册算例 | NVCC 对象 | 接口测试 | 安装示例 |
|---|---|---:|---:|---:|---|
| CPU | NEWTONIAN | 16 | 0 | 5/5 | Sod_beginner.par、Sod.par |
| CPU | SRHD | 3 | 0 | 2/2 | SrWave.par、SrBurn.par |
| CPU | BOTH | 17 | 0 | 6/6 | Sod_beginner.par、Sod.par、SrWave.par、SrBurn.par、ModelSwitch.par |
| CUDA | NEWTONIAN | 16 | 36 | 5/5 | Sod_beginner.par、Sod.par |
| CUDA | SRHD | 3 | 2 | 2/2 | SrWave.par、SrBurn.par |
| CUDA | BOTH | 17 | 38 | 6/6 | Sod_beginner.par、Sod.par、SrWave.par、SrBurn.par、ModelSwitch.par |

安装测试使用全新前缀。逐字节核对三个真实 EOS 表、许可证、第三方清单和选中的示例。运行安装后的程序，逐项预检，在单独工作目录推进 Sod 或 SrWave，确认生成了后续文件。双模型同时运行这两个例子，另外用 ModelSwitch 原文和单行变体预检。测试前后安装文件的清单与散列相同。

- [负例](../../tests/api/configuration/test_case_selection.py)从正式运行、检查配置、运行预检三条路径进入。检查错误代码、失败状态和未创建输出目录。仅缺编译能力的内置算例有明确的补编命令。`SrWave` 切到牛顿模型需 BOTH。仅牛顿程序对 `Sod` 的 SRHD 请求也会先指出初态冲突。初态或引力不兼容时，须先解决物理冲突。另用缺失算例叠加 `newtonain` 和 `grhd` 做双向检查，修复前 12 次完整错误里都有无效的补编提示，修复后全部要求先纠正模型。
- 迁移诊断实现时也改动了原来的公共头。第 8 步留下的 CUDA 构建目录以 `--parallel 1` 首次更新，NEWTONIAN 重编 78 个 C++ 与 36 个设备对象，用时 2,436.49 秒。BOTH 重编 92 与 38 个，用时 2,540.59 秒。SRHD 重编 45 与 2 个，用时 171.19 秒。以上包含同期的算例选择、注册和重新链接，不能单独归因于一个头文件，也不能与 AUTO 冷编译直接比较。
- 随后调整算例与模型同时缺失时的处理，修改策略和配置入口。相同的三个 CUDA 目录分别增编 18、19、11 个 C++ 对象，均未重编设备对象。以下单独测量文案修改。
- 在隔离的牛顿 CUDA 目录里，修改并恢复一条 SRHD 未编入的英文提示。两次分别用时 21.48、23.05 秒。每次只重编 HydroModel.cpp 和记录源码摘要的 BuildIdentity.cpp，再重新链接。36 个在用的 NVCC 对象及两份闲置的 SRHD 对象均逐文件不变。临时提示实际出现在程序的配置 API 中，恢复后的源码、内嵌身份与程序散列均匹配起点，两端空编无动作。
- 在隔离副本中增加 LocalTube 和外部 my_cno 网络，关闭 OpenMP、KLU、CUDA。依次选择 NEWTONIAN、BOTH、SRHD、BOTH，再停用网络。各次注册 17、18、3、18、18 个不同算例，LocalTube 在含牛顿模型的四次构建中均能推进。前三个含网络且含牛顿模型的程序各跑 BurnOneZone 25,095 步到 10⁻⁶ s，氢质量分数下降约 1.26315 × 10⁻⁶，无地板修复。每组 3 份绘图文件与 3 份检查点共 156 个数值数据集，逐一比较形状、类型、数据字节和输出时刻，三组完全一致。本次改变网络集合时另有 66 个 C++ 对象重编，这项成本与切换模型分开记录。停用网络后，生效检查给出包含 `ARCH_CUSTOM_NETWORKS` 和构建命令的提示，未创建输出目录。

以三个 CPU 程序的实际注册集为准，将 17 个内置名称和一个未知名称分别与牛顿、SRHD、未知模型配对，共检查 162 种策略结果。工具测试共 689 项通过。构建图检查按 Ninja 单条规则核对 NVCC 任务所属的池，在 Linux 与 Windows 两种路径分隔符下覆盖错误的池名、同前缀的池名以及相邻规则的误匹配。Windows 生成图与实跑情况见[原生构建与启动](#windows-原生构建与启动)。

## Linux Core 与 Desktop

[验收源码](https://github.com/Shiro-Akane/ARCH/commit/3f8c7f57a592f754f70be2664448f67321afddd9)使用 WSL Ubuntu、GCC 12、CUDA 12.3 和 SM 86。关闭编译缓存，保留已准备好的依赖。运行前后逐文件核对 1,551 项输入，包括 4 个 LFS 实体文件。表中 N、S、B 依次为 NEWTONIAN、SRHD、BOTH。对象数来自目标程序的编译图，排除测试与前端资源。实跑列只计构建后启动并检查过的程序。

| 预设 | 生产对象 | 其中 NVCC | 实跑 | B 复用的 N、S 设备对象 |
|---|---:|---:|---|---:|
| `linux-core` | 176 / 145 / 187 | 0 | N、S、B | 无设备对象 |
| `linux-desktop` | 176 / 145 / 187 | 0 | N、S、B | 无设备对象 |
| `linux-core-with-cuda` | 228 / 153 / 244 | 36 / 2 / 38 | N、S、B | 36 / 36，2 / 2 |
| `linux-desktop-with-cuda` | 228 / 153 / 244 | 36 / 2 / 38 | S | 未做切换 |

四个预设共检查 12 份配置，实跑 10 组。两个 CUDA 预设的 38 条 NVCC 命令在统一构建目录名后逐项相同。据此在进入 NVCC 前停止了 Desktop 重复的牛顿冷编译，保留其 N、B 编译图。S 使用 Desktop 预设实际编译、打包并运行。

在同一个 Core CUDA 目录按 N → S → B 顺序构建，三次构建分别用时 1501.21、97.867、47.786 s。后两次是改选模型后的增量时间。B 使用的全部 38 个设备对象与各自单模型构建的命令、修改时间和内容散列一致。只需一种模型时，配置该模型即可。增编另一种模型可以保留先前目录。

每个实跑项都检查[目标与浮点选项](../../validation/srhd/build_graph.py)、[注册表与预检](../../tests/api/configuration/test_case_selection.py)。N、S、B 各有 16、3、17 个内置算例，B 等于两边并集。四次 Desktop 启动检查原生 Electron、Host、配置与实际程序。两个桌面包均核对 Node、Host、前端资源、许可证和读图依赖，随后用包内运行时与相应 Core 执行 SrWave 及一次续算，分别发布 3、1 帧。CPU 双模型包另用 Sedov 读取三维输出 3 帧。详见[界面与文件验收](SrhdStudioAcceptance.zh-CN.md)。

## Windows 原生构建与启动

[本次验证源码](https://github.com/Shiro-Akane/ARCH/commit/8da7c70c8561af00b733e10a90cc675f62848b90)使用 Release 配置。CPU 使用 UCRT64 与 GCC 16.2，CUDA 使用 MSVC 19.44 与 NVCC 12.9.86，`native` 选中 SM 86。主机启用 OpenMP 与 KLU。CUDA 配置未找到 cuDSS，设备燃烧使用 DenseLU。开始和结束时均核对 1,555 份输入与其中 4 份 LFS 实体文件。表中 N、S、B 分别指仅牛顿、仅 SRHD 和双模型。对象数依此顺序排列。四个预设的 12 组组合都检查构建图，实跑列的 7 组另外完成编译、链接与启动。未实跑的 5 组只核对对象归属和编译规则。共享方程的解析解和收敛检查见 [Linux 数值复核](SrhdReview.zh-CN.md#数值复核)。

| 预设 | 生产对象 | 其中 NVCC | 实跑 |
| --- | ---: | ---: | --- |
| `windows-core` | 176 / 145 / 187 | 0 | N |
| `windows-desktop` | 176 / 145 / 187 | 0 | S、B |
| `windows-core-with-cuda` | 230 / 155 / 246 | 36 / 2 / 38 | S |
| `windows-desktop-with-cuda` | 230 / 155 / 246 | 36 / 2 / 38 | N、S、B |

- 旧目录里可跟踪的 90 个对象中，62 个在更新源码后仍保持内容和时间戳。在只选 SRHD 的 CPU Desktop 和 CUDA Core 中先编 `arch_hydro_common`，完成应用时各复用 18 个项目对象。CUDA Core 还分段构建 `arch_cuda_srhd`，其 8 个对象全部复用。
- 在 Desktop CUDA 目录先构建 N，再改选 S、B。B 复用 N 侧 36 / 36 个、S 侧 2 / 2 个设备对象。三份注册表的内置算例数为 16、3、17，双模型恰为单模型的并集。
- 每种 Desktop 实跑组合均核对 Host 与实际程序。CPU 包在系统临时目录重命名时遇到 `EPERM`，改用本次打包专属的临时目录后成功。两个便携包各用随附的运行时检查 SrWave 运行和续算，以及三维牛顿 Sedov 的绘图与读数。[初态预览](SrhdStudioAcceptance.zh-CN.md#按算例选择预览字段)中，仅 SRHD 的程序对 SrWave 和 BurnGradient 各返回 8 个字段。两种双模型程序从牛顿切到 SRHD 再切回，字段数依次为 6、8、6。切回后的数据与第一次相同。在 CUDA 预设下，能核实所选程序与预览结果的身份，但 Studio 仍报告 `freshness-unknown`，不能据此证明所有编译器输入都未变化。

### Windows 链接内存与编译诊断

在这台机器上，牛顿 CUDA 后端分段编完，桌面程序仍在 MSVC 链接时触及内存保护。单路 Ninja 构建只限制同时执行的构建任务数。本次复验在牛顿和双模型的 Desktop CUDA 构建进程中设置 [`LINK=/CGTHREADS:1`](https://learn.microsoft.com/en-us/cpp/build/reference/cgthreads-compiler-threads?view=msvc-170)，保留 `/LTCG`、Release 优化和严格浮点。单线程仍可能需要较大的内存。

复验工具只给所启动的 `link.exe` 指定 3,456 MiB 的[工作集上限](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-setprocessworkingsetsizeex)。两次完整链接所在进程组的提交量峰值分别为 7,668、10,217 MiB。双模型这次链接最低可用物理内存为 1,540 MiB，最低系统提交余量为 1,304 MiB。驻留内存与提交量是两项不同的限制。上述设置只用于本机复验，项目预设保持不变。Windows 的增量编译用来核对功能和对象复用。比较首编耗时需要同一平台、同一并发度下的空目录构建。

把 7 组实际构建、分段编译和同批中断记录里的编译警告按文件、行号与诊断号归并，可定位到 8 个文件的 149 处。头文件被多次编译，同一位置可以重复出现。8 个文件与[主线基准](https://github.com/Shiro-Akane/ARCH/commit/bbfbca5466983c2c9be9188be54909fb3d3eeba7)逐字节相同，包括 [AMR 缓存](../../src/amr/AMRControl.h)、[核反应率](../../src/physics/network/)和[扩散系数](../../src/physics/diffusionCoe/diffusion_math.hpp)。另记录 GCC 串行执行 LTO 的提示和 Studio 资源包大小提示。保留这些诊断，没有关闭警告。

### 两处主机端兼容性修复

1. [AMR 分区验证](../../src/amr/topology/AmrTree.h)在 MSVC 上不能使用原有的 128 位整数扩展。每轴细网格坐标最多用 20 位，三维覆盖量最多为 2⁶⁰。先排除重叠和越界，再用 64 位无符号整数精确求和。[同一测试](../../tests/host/amr/test_topology_transaction.cpp)覆盖完整分区、单格空洞、重叠与越界。GCC 下分别使用新旧实现，MSVC 下使用新实现。
2. [设备重网格](../../src/cuda/srhd/Regrid.cpp)在迁移完成后提交新拓扑。MSVC 的 `std::map` 移动构造可能分配内存。改为就地交换拓扑各成员，仍在编译期检查交换不会抛异常。Linux 重新构建仅 SRHD 的 CUDA 程序，12 项测试全部通过。Compute Sanitizer 对[迁移和失败回滚](../../tests/host/srhd/test_srhd_mesh.cpp)报告零错误、零泄漏。

最终的 Linux 双模型程序单独验证。对照[完整构建](https://github.com/Shiro-Akane/ARCH/commit/8bcf3cc872e16075e29e91ef415685d20455bc8b)的 NVCC 命令、实际依赖、项目文件和 9 份生成输入，确认设备单元没有读取变动文件。另用临时 Ninja 文件复用 38 个已校验的 CUDA 对象，保留其余 140 条命令。重新编译主机代码并链接，复核对象摘要、程序注册和 4 项拓扑与设备测试。此过程只用于复验，用户仍用正常的 CMake 命令增编。

在 WSL 比较两次修复前后的同一组 Studio 运行。八个一维任务共 20 份绘图文件和 20 份检查点。排除程序来源组后，930 份数据集和 278 个数值属性一致。三维 Sedov 固定单线程时 100 份数值数据集逐位一致。两次 Studio 运行有 3 份不同，集中在两帧 `VELX` 和终点检查点的 `mom_u`，最大绝对差 6.78 × 10⁻²⁶。逐格复核两步增量，均属于[已有的 125 种粗面插入顺序](SrhdStudioAcceptance.zh-CN.md#判别三维-sedov-的并行舍入)允许的集合。

### 桌面程序与跨系统文件

在 Windows 和 WSL 用同一提交、相同输入分别启动 7 个 Studio 项目，含 SrWave 的两次续算。每端有 9 个任务、23 份绘图文件。文件序号、时刻、相对路径、数据类型和形状逐一配对，共检查 395 组数组，其中 93 组有逐位差异。热传导与燃烧沿用[原有收支与状态判据](SrhdSwitchAcceptance.zh-CN.md)。三维 Sedov 的跨系统差异单列为观测，不扩大精度承诺。

跨系统的 115 组 `Grid` 数据集逐位一致。下表分开记录 `Data` 中的差异。每次比较同一帧的同一字段时，用最大绝对差除以两端绝对值的最大值。若全为零则记为零。每行只列出最大的比值。此表用于定位差异，原验收阈值保持不变。

| 算例与后端 | 逐位不同 / 比较的数组 | 最大比值 | 对应字段 |
| --- | ---: | ---: | --- |
| SrWave，CPU 与 CUDA 含续算 | 0 / 104 | 0 | 全部相同 |
| BurnGradient，牛顿 CPU | 38 / 57 | 1.114 × 10⁻¹² | ENUC |
| BurnGradient，牛顿 CUDA | 4 / 57 | 7.002 × 10⁻¹⁶ | TEMP |
| BurnGradient，SRHD CPU | 43 / 81 | 1.693 × 10⁻¹¹ | ENUC |
| BurnGradient，SRHD CUDA | 6 / 81 | 4.023 × 10⁻¹⁶ | TEMP |
| 三维 Sedov，牛顿 CPU | 2 / 15 | 7.721 × 10⁻²⁴ | VELX |

同一燃烧算例在 CUDA 上的两种模型的差异都出现在压力和温度，SRHD 另有热导率。各自绘图文件中其余字段，包括各物种丰度，均逐位相同。

在仅 SRHD 的 CUDA 桌面程序中，两次截图后立即关闭窗口。Electron 均在 `will-quit` 之后报告 `GPU state invalid`。两次的模型识别与 Host 退出检查均通过。另一次截图后保留窗口两秒，再核对渲染器状态和页面标题，正常关闭且没有复现该消息。这一现象仍值得在交互式退出时留意。

原生 WebGL2 回读 20 次，共 676 个像素，最大通道差 1 级。

### Windows 测试的选择与修正

在 110 个根目录测试文件中，先取 25 个 Windows 专用或混合测试文件。首次执行 132 项，通过 118 项，失败 11 项，跳过 3 项。逐一核对失败原因。

- 7 项来自 `host-desktop.test.ts` 和 `host-plotfile-disconnect.test.ts`，依赖 POSIX 脚本、Linux 构建或 `/proc`。将这两个文件与 Slurm 和流体配置测试一起在 Linux 复验，14 项全部通过。Windows 使用原生桌面、构建和实际 Worker 检查。
- 3 项来自本机测试配置。修正私有搜索路径、资源编译器路径和 CUDA 工具 JSON 的传入方式，见[测试说明](../../studio/tests/README.md)。另有 1 项断言使用了旧错误消息。

使用[修订后的测试](https://github.com/Shiro-Akane/ARCH/commit/c7da8272a55a5d4c2b02a42811e006d109c49933)复跑其中 23 个文件，120 项通过，2 项按平台跳过。跳过的两项是 Slurm 和 Host 配置测试，均已在上述 Linux 复验中执行。

单独运行[终端交接](../../studio/tests/host-windows-handoff.test.ts)。旧输入把固定字符串当作运行计划标识，在启动之前就被拒绝。修正后每次启动使用独立 UUID。使用实际 Host、Worker 和进程管理器发起三次启动。第一次在 Host 退出后继续运行，第二次被互斥检查拒绝。停止第一次并确认清理后，第三次运行可以启动和停止。测试用隐藏程序接收 Windows Terminal 参数，未检查可见终端窗口。

此处仅统计专项测试。未在 Windows 执行整个 `npm test`。

## CPU 持续集成

[原生 CPU 任务](../../.github/workflows/ci.yml)先按原配置运行牛顿全套测试和低密度回归，再在同一目录改选 S、B。S 运行本模型的全部非工具测试。B 只构建真实调用所需的两个目标，核对注册、CLI、同一程序的牛顿 → SRHD → 牛顿切换和含横速的精确解。三次均检查编译图。默认用户构建仍只选牛顿。

[结果检查](../../tools/check_ci_results.py)分别核对模型所需的测试名、CTest 实际清单和 JUnit。即使报告完整，进程失败也会令任务失败。本地注入单项失败、缺少 `srhd_heat`、跳过和退出码 23，四种情况均被拦截。工作流静态检查和 690 项工具测试通过。

本地在 KLU 开启、`-march=native` 不变的目录重配，N、S、B 的非工具清单为 76、9、84 项，B 为两者并集。另用现有 CPU 程序复核三套编译图、牛顿的 5 个相关测试、S 的全部 9 项（此程序未启用 KLU）及 B 的上述检查。此处记录测试选择与判定逻辑。另有[从空目录执行的本地重放](SrhdReview.zh-CN.md#数值复核)。托管平台的状态以对应提交的实际检查为准。

## 复验

用 [Core 构建流程](../guides/Build.zh-CN.md)准备所选目录。以下以含 SRHD 设备入口的双模型为例。保持硬件、数据表、运行库和资源护栏满足该配置。先给 `prefix` 指定一个新的安装目录。

```bash
set -eu
profile=linux-core-with-cuda
b=build/$profile
cmake --preset "$profile" -DARCH_HYDRO_MODELS=BOTH -DARCH_ENABLE_SRHD_CUDA=ON
cmake --build --preset "$profile"
python validation/srhd/build_graph.py "$b" BOTH --srhd-cuda
python tests/api/configuration/test_case_selection.py "$b/bin/ARCH" BOTH simulation
cmake --install "$b" --prefix "${prefix:?Choose a fresh installation path}" --component Runtime
python validation/srhd/installed.py "$prefix" BOTH
```

仅 CPU 或未选 SRHD 设备实现时，省略 `--srhd-cuda` 并使用相应的构建目录与模型名。安装示例只说明入口可用。热流、燃烧、守恒和跨端续算的验收各有独立判据。
