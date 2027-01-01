# ARCH 可切换流体模型的实施与验收计划

在 `physics/srhd` 分支上，一次运行选择一种方程。在双模型程序中，[BurnGradient 共用输入](../../simulation/BurnGradient/ModelSwitch.par)支持从初态切换牛顿流体和 SRHD，同时保留燃烧、热传导与 ENUC 加密。切换只需改 `hydro_model`。两次运行的状态解释、特征速度和积分器可以不同。已有检查点必须用原模型续算。

先看[构建选择](../guides/Build.zh-CN.md#流体模型与分段编译)、[物理适用范围](../Reference.zh-CN.md#切换流体模型)和 [Studio 指南](../guides/Studio.zh-CN.md)。SRHD 的证据覆盖单进程、一维 Cartesian。MPI 另有验收范围。

## 分支进度与验收入口

| 已完成范围 | 查阅位置 |
|---|---|
| 0–2.5　基线、构建选择、预检与调度 | [主线拆分记录](README.md)。主线单独接收了构建调度与预检改进。模型选择留在本分支 |
| 3　牛顿状态读写 | [内存布局、CPU 和 CUDA 对照](SrhdStateAcceptance.zh-CN.md) |
| 4–6　SRHD 单块、多块、AMR 和燃烧 | [方程、误差预算与实际范围](SrhdCpuAcceptance.zh-CN.md) |
| 7　纵向热传导与模型切换 | [热流方程及检验](SrhdHeatConduction.zh-CN.md)、[一行切换验收](SrhdSwitchAcceptance.zh-CN.md)、[构建与性能](SrhdBuildAcceptance.zh-CN.md) |
| 8　CUDA 与按需编译 | [CPU 与设备对照、内存、构建及实测](SrhdCudaAcceptance.zh-CN.md) |
| 9a　可执行能力与安装 | [算例、诊断、增量构建和运行包](SrhdIntegrationAcceptance.zh-CN.md) |
| 9b　Studio 与发布跟踪 | [模型显示、三维体绘制与受管文件](SrhdStudioAcceptance.zh-CN.md) |
| 9c　Linux 预设与桌面包 | [四个预设、10 组实跑与 2 组编译图](SrhdIntegrationAcceptance.zh-CN.md)、[界面操作](SrhdStudioAcceptance.zh-CN.md) |
| 9d　CPU 持续集成 | [同目录按需增编、测试清单与切换](SrhdIntegrationAcceptance.zh-CN.md#cpu-持续集成) |
| 9w　Windows 原生验证 | [预设、分段编译、预览、运行包和跨系统对照](SrhdIntegrationAcceptance.zh-CN.md#windows-原生构建与启动) |
| 集成复评　Studio | [构建检查、初态字段与原始选点](SrhdStudioAcceptance.zh-CN.md#按算例选择预览字段) |
| 集成复评　求解器与构建 | [状态契约、预览依赖、数值与编译检查](SrhdReview.zh-CN.md) |
| 集成复评　主线对照 | [八次干净构建、按需增编、自定义网络与牛顿运行回归](SrhdRegression.zh-CN.md) |

## 当前实现的分工

| 问题 | 维护入口与约束 |
|---|---|
| 当前程序能运行哪些模型和算例 | [模型](../../src/core/policy/HydroModel.cpp)和[内置算例表](../../cmake/project/HydroCases.cmake)描述编译选择。实际注册和预检由可执行文件回答。用户算例仍通过公开头文件注册 |
| 何时确定后端 | [运行预检](../../src/driver/dispatch/ExecutionPreflight.cpp)核对模型、物理组合和设备条件。[启动分派](../../src/driver/SolverDispatch.cpp)在推进前确定执行路径 |
| 如何保存和更新流体 | 牛顿三槽沿用原布局。SRHD 的质量、动量、能量、组分与热流按自己的契约解释。[推进](../../src/driver/srhd/)控制步长、阶段、迁移和回滚。[数学实现](../../src/numerics/srhd/)由 CPU 与 [CUDA](../../src/cuda/srhd/)共用。两端分别管理内存 |
| 什么证据能确认一行切换 | 对照同一输入在两种模型下的生效计划、实际源项、热流、重网格、收支和续算。[脚本](../../validation/srhd/)保留物理参考与失败反例 |

[主线调用关系与设计依据](SrhdDesignBasis.zh-CN.md)保留第 1–7 节的基线分析，包括状态读写、模块耦合、模板、按需编译和 R1–R4 的边界。下面第 8 节列出最初的放行条件，表内节号沿用该分析。步骤编号和节号相互独立。以各项实测页登记的范围判断能否使用。

工程约束见[实现所有权](ImplementationOwnership.md)、[配置契约](ConfigurationContractPlan.zh-CN.md)、[数值验收标准](CudaReleaseStandard.md)与[验证模块](../../validation/README.md)。

## 8　实施顺序与验收

以下按可独立审查的变更拆分。每一步提交同版本的正例、负例和真实消费者结果。未验收的组合在正式运行入口保持不可选，开发测试可以直接链接数学模块。R1 可立即独立进行，R2 先支持现有牛顿文件，R3 依赖发布关联，SR 字段随输出版本接入。

| 步骤 | 修改范围和前置条件 | 解锁下一步的证据 |
|---|---|---|
| 0　冻结牛顿基线 | 同提交、同硬件重建默认 CPU / CUDA。清点公开配置、算例、边界、网络、已有测试和实际编译对象 | 记录合法组合与错误、当前 CLI 和 Studio 读写、二进制身份、编译/执行基线。对照 [运行矩阵](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/backend/verify_runtime_matrix.py)、[Sedov AMR](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/backend/run_sedov_amr_timing.py) 和 [微物理计时](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/backend/run_microphysics_timing.py)。本步未过不改热循环 |
| 1　加入模型身份与结构化错误 | 第 2、6 节。仅牛顿可执行，主程序、API 和 Studio 的解析共用同一结果 | 缺省与显式 newtonian 等效。未知值、未编入、尚未实现、缺资产、禁配各有独立诊断。正式运行与 [API](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tests/api/inspection/test_execution_preflight.py) 一致。[计划测试](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tests/host/driver/test_resolved_execution_plan.cpp) 覆盖显式及 auto，未产生输出 |
| 2　先隔离牛顿目标 | 第 5 节。保留原实现，移动绑定与依赖。先验证单牛顿和通用层可各自编译，再用测试入口检验裁剪 | 默认 preset 和安装不变，用户算例和网络脚手架照常。公共层无牛顿专属强符号依赖。默认构建无 SR 数学对象。单 SR 未可运行时明确拒绝正式配置 |
| 2.5　CUDA 分段并行 | 第 5.4 节。自动估算资源并安排并行任务，提供手动覆盖，保留已有物理组合 | 串行与自动两套完整冷编译的墙时和峰值可核查。构建图、用户入口、运行性能与数值对照通过。构建指南说明默认推荐、手动调优和回退 |
| 3　分开状态解释 | 第 3 节。先接视图、统一初态、边界、派生场和保存前校验，给旧路径增加防误用测试 | 类型错配编译失败，错误运行视图不能创建。牛顿未改路径逐位对照。三槽、物种、ENUC、回滚与设备内存增量符合预算。[驻留测试](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tests/host/driver/test_state_residency.cpp) 与 [预览会话](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tests/api/session/test_preview_session.py) 通过 |
| 4　SR 数学叶子和最小 CPU | 第 3 节。平直 Cartesian、单进程、1D 均匀单块、Ideal、HLLE、PCM，明确边界组合。接入初态、CFL、输出和本模型 fresh restart 后才开放第一档 SRHD / BOTH | 解析静止态、冷流、接近光速、横向速度、近真空、非法态、P2C↔C2P 双向残差及独立 Riemann 参考。平滑收敛、强激波位置、周期守恒和低速极限。单 SR 无牛顿求解器，BOTH 同模型对照通过 |
| 5　多块、MUSCL 和 AMR | 先无加密多块，再粗细 ghost，再迁移、reflux、动态重网格、失败恢复。每项分别登记可用维度。2D/3D 需额外方向、边角和对称性用例 | 均匀解零漂移、父子积分、跨级接触面及斜向激波、常值和斜率受限退化、非均匀分块守恒。迁移/回流失败注入含无燃烧路径。[已有 AMR / restart 框架](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tools/validate_cuda_amr_restart.py) 扩展模型字段，保留牛顿原判据 |
| 6　恒星 EOS 和燃烧 | 第 4.1 节。先签核单位与能量基准，随后 Helmholtz 恢复、aprox13、一个 ODE、移动单区与流体联算，最后扩展其他方法 | EOS 边界、组成导数、能量审计和时间系独立验证。燃烧开启确有组分与热响应。ENUC-AMR 触发可解释。缓存反例、失败子步恢复、分段续算等效 |
| 7　热传导与一行切换 | 第 4.2 节。选定输运方程及必要字段后完成热传导，再分别做组分和黏性。首先只发布已验证的热传导组合 | 见下方双运行验收。热流弛豫和信号传播、扩散极限、稳定步长与跨级能动量收支通过。未通过的通道明确报告支持范围，不得因热传导通过就声明全部输运可用 |
| 8　CUDA 分批对齐 | 数学函数从第 4 步起保持可供设备调用。每个 CPU 组合验收后，可并行推进对应 GPU 路径。按均匀、AMR、燃烧、输运逐项开通 | [迁移](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tests/cuda/amr/test_cuda_regrid_migration.cu) 与 [事务](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tests/cuda/amr/test_cuda_regrid_transaction.cpp) 扩展。做设备内存/同步检查、同终点 CPU 对照、同后端 fresh restart 和跨端比较。核对传输量、寄存器、占用率、显存与原有牛顿吞吐 |
| 9　发布及后续 | 第 5、6 节编译全矩阵与 Studio，R1–R3 分别验收。曲线坐标、GRHD、物理辐射追踪各自追加契约 | 仅发布有回归证据的模型 × 后端 × 维度 × 几何 × AMR × 模块组合。未完成的引力或时空能力不出现在可运行列表 |

### 8.1　最终用户验收脚本应证明什么

1. 保存同一份可双用 BurnGradient 输入。用隔离的工作目录运行并确保相对路径解析到相同的资产，输入文本逐行差异只允许 `hydro_model`。两次均从初态开始，输入表和算例源码身份相同。用 BOTH 依次跑牛顿 → SR → 牛顿，分别对照仅牛顿和仅 SR 的对应运行，确保没有残留选择。
2. 比较预检与生效计划。网格、材料、网络、各激活开关、边界、精度、阈值相同，仅允许模型、已声明的模型专用算法及其必然派生项不同。切回牛顿，显式设置、自定义参数和原文件注释均保留。`auto` 的选择记录各自原因。
3. 对每个模型检查实际阶段计数、接受的燃烧子步、ΔX、ENUC、热导率、热通量、收支残差与 ENUC 加密历史。安排反应冻结、无温差对照和有梯度正例。对比相同物理时刻，允许 dt、AMR 树及两套物理结果不同。对比跨模型只在已证明的低速、低比焓修正极限要求收敛。
4. 每模型做中途重启、连续运行、CPU 与已支持 CUDA 对照。反向尝试跨模型重启、错误布局、同 γ 异模型、缺字段与旧版本损坏，全部在发布前拒绝。SNIaCoupled 尝试切 SR 时明确显示自引力和算例约束，切回后仍能原样运行。
5. 每一类新算例提前冻结参考解、误差范数、网格序列、允许阶数、守恒收支、修复预算和失败策略。已有标准原样保留，例如现有耦合脚本组分归一化与界限预算 10⁻¹²。新 SR 门槛按条件数、离散误差及独立参考先行核准，不从首次运行结果倒推通过线。CPU 与 GPU 一致只能证明后端一致性。

### 8.2　编译与性能的回归矩阵

- **集合维度**　NEWTONIAN / SRHD / BOTH × CPU / CUDA。Linux 与 Windows 在原支持范围内验证，核心和桌面 preset 至少做配置、构建与启动。测试开关开/关、IPO 适用构型、严格浮点、OpenMP 和自定义网络各有覆盖。单一集合检查不存在未选模型的实现目标、强引用和隐式模板实例。
- **增量维度**　干净首编、无修改再编、只改 SR 单元、只改牛顿单元、改共用头、单模型 → BOTH → 单模型 → BOTH，比较最终干净构建。以编译数据库、依赖文件、链接映射、归档成员、生成清单、实际注册与二进制探测交叉核对，不能只看链接后的符号。检查每个启用算例恰注册一次，关闭项没有残留。公共头预处理与类型布局检查防止集合宏导致定义不一致。
- **性能维度**　同编译器、硬件、并行度、构建类型、编译缓存策略和资源护栏，分别记录 configure、CPU 编译、NVCC、最终链接耗时、峰值常驻内存、对象数和体积。运行记录格点更新吞吐、阶段耗时、拒步、主机和设备峰值、拷贝量。批量重复测量给出中位数和离散度。默认牛顿与原始 main 对比，BOTH 跑牛顿再与 NEWTONIAN 对比。稳定超出预先确定的噪声带先定位，避免用精度、算例裁剪或更高并行度掩盖退化。
- **证据边界**　旧构建的缓存只可用于核对结构。对照应使用可追溯的同源基线和明确的差异清单。保留完整日志于仓库外。

### 8.3　Studio 验收

扩展 [三维初态](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/tests/preview-volume.test.ts)、[原生 AMR](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/tests/amr-native-volume.test.ts)、[概览](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/tests/plotfile-overview.test.ts) 和 [断开取消](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/tests/host-plotfile-disconnect.test.ts)。用非等长三轴斜坡查转置、翻转和纵横比，用常密度球和长方体对照解析弦长，用同一常值场重网格前后查重复计数，用小热点核对最大值位置和切片读数。检查透明度对步长的敏感性。注入半写、重名、重启、文件替换、无字段、丢帧、超预算、取消和 GPU 上下文丢失，验证始终显示明确来源与最近可信帧。R1 无需等待 SRHD 的物理资格。

---

## 验收边界

本轮完成了单进程、一维平直 Cartesian 的 SRHD 实现与第 9 步的平台检查。按[复评结论](SrhdReview.zh-CN.md#复评结论)保留两套物理契约和后端各自的内存管理。默认牛顿单独构建。双模型的短扩散计时偏高，量级与复测范围见[牛顿回归](SrhdRegression.zh-CN.md#牛顿耗时增幅与复测)。三维体绘制适用于已有的三维数据。

多维 SRHD、曲线坐标、组分扩散、黏性、引力、GRHD 与物理辐射输运需要各自的物理定义与验收。
