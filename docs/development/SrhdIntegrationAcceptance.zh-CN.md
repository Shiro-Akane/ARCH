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

以三个 CPU 程序的实际注册集为准，将 17 个内置名称和一个未知名称分别与牛顿、SRHD、未知模型配对，共检查 162 种策略结果。工具测试共 689 项通过。构建图检查按 Ninja 单条规则核对 NVCC 任务所属的池，在 Linux 与 Windows 两种路径分隔符下覆盖错误的池名、同前缀的池名以及相邻规则的误匹配。Windows 生成图另在 UCRT64 的 NEWTONIAN 及 MSVC 与 CUDA 的 BOTH 配置上核对过，原生运行单列验收。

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
