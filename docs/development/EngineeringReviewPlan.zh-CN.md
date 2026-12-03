# ARCH 工程审查与执行计划

2026-12-03（JST）统一修订。审查基线为 `main` 的 `2e05e66e3b09e3890488fb872cd842b1885f71e4`（`v1.4.1`）。第 1–4 节给出工程判断与证据，第 5 节是唯一执行表，第 6 节区分既有实测与本次复核，第 7 节记录工作树交接，第 8 节记录交付前的独立复核。A0、A1、B1、B2、R1、E1、P1、V1、K1 及 T1–D1 已完成。日常工作树为 `/home/shiroakane/ARCH`，本次交付分支为 `docGUI/optimSSHverfi`。各项实施结果与验收环境见第 5 节。

## 1. 谁决定算法，谁执行算法

下表记录实施前的架构基线，各项改动的结果见第 5 节。审查一项扩展时，先沿正常入口记录谁解释输入、谁判定适用性、谁执行算子、谁拥有资源、谁发布结果。把“新增一个已获准的算例”“增加一种扩散方法”“更换执行提供方”分别走一遍。需要跨模块重复编辑同一事实才构成收敛理由。涉及编译期类型、外部协议、跨地址空间或事务时，指出适配提供了什么保证。优先缩小已有接口或删除失去生产调用方的转发，拟增公共接口时说明哪些实际消费者共享契约，或指出需要它的 ABI、设备或外部协议边界。

| 复核链路 | 审查基线与维护代价 | 归属与验收 |
| --- | --- | --- |
| **策略标识与物理实现** | `PolicyDescriptor.h` 同时带入名称、绑定标签与整套执行计划。按 `src` 中的源码直接引入计，排除 `driver`、`cuda`、`api` 后，仍有 12 个文件直接包含它，覆盖配置、EOS、边界、烧核、扩散及重启。CPU 的几何度量测试对象也在已生成的 Ninja 依赖中同时读到该头和生成的网络注册头。这个计数定位重编扇出，未证明每条依赖均可去除。 | A1 以一个现有生成网络和 RKL 为例，分别列出公开名称、已解析 ID、CPU/CUDA 的绑定以及生成目标。B2 收窄构建依赖，并同步验证复用这些链接命令的夹具。直接 include 的扇出记入 A1；只有 E1 或 R1 确有具体消费者需要调整时，才由该模块单独收窄并做独立编译和最终链接，其余留置。保留注册与支持判断的唯一来源、扩展网络的生成 ID 和独立 checkpoint 身份。 [注册与绑定](../../src/driver/dispatch/PolicyDescriptor.h) · [执行值类型](../../src/driver/dispatch/capability/ResolvedExecutionPlan.h) · [配置消费](../../src/core/config/InputResolution.h) · [编译清单](../../cmake/cuda/CudaBurnNetworks.cmake) |
| **EOS、初始化与 Run** | 演化预检通过 `resolve_execution_plan` 解释 `tabular`，Preview 和 `ProblemHelper` 使用的 EOS 配置重载又各写一次名称与表维数映射。带 ID 的执行重载已经存在。预检还先读 rank，随后再独立读同一来源以校验耦合。底层读取器已经拒绝非法 rank。 | E1 先让三个入口共享同一映射规则。单次演化预检可在自己的调用栈内复用当次来源信息。保留 InitialState 和 Evolution 各自需要的检查，按调用生命周期借用，维持检查点指纹、错误类别、缓存失效及耦合拒绝。预览与 Run 在各自请求中重新读取变动输入。 [演化选择](../../src/driver/dispatch/PolicyDescriptor.h#L646-L683) · [预检](../../src/driver/dispatch/ExecutionPreflight.cpp) · [模型初始化](../../src/core/problem/ProblemHelper.cpp) · [配置重载](../../src/physics/eos/eosdispatch.h#L319-L331) · [源格式拒绝](../../src/physics/eos/eosdispatch.cpp#L24-L48) |
| **启动接口与执行器** | `--check-run` 与 `DispatchSolver` 已共用 `ResolveExecutionPreflight`，两处仍重复选择用户边界并在回调身份上追加 case 源码摘要。CLI 另在创建输出目录前先查边界。`run_simulation` 把四项必需输入声明为默认空指针，函数开头即拒绝空值，唯一生产调用已全部传入。 | P1 首先只共享产生演化边界身份的值逻辑，保留各入口的 RAII 生命周期。表达 Driver 必填输入另作一项提交。优先复用已有预检值类型，引用的所有者必须活到 Driver 退出。CLI 的输出前拒绝、回调的线程作用域及嵌套恢复、API 的无网格无推进、显式设备失败与构造前 auto 回退分别观察。初态预览保有自己的边界作用域。 [公共预检](../../src/driver/dispatch/ExecutionPreflight.h) · [API](../../src/api/inspection/ExecutionPreflight.cpp#L69-L96) · [CLI](../../src/main.cpp#L64-L78) · [演化](../../src/driver/SolverDispatch.cpp#L187-L214) · [作用域](../../src/physics/boundary/UserBoundary.h#L378-L409) · [Driver](../../src/driver/Driver.h#L41-L63) · [唯一生产调用](../../src/driver/dispatch/bindings/DispatchImpl.h#L119-L132) |
| **算子、调度与设备** | RKL 的方法在 CFL、阶段执行及单块转发中多次选择。Host 单块和多块、CUDA 调用方共享系数与阶段语义，但 ghost、reflux、修复权重与状态发布有真实差别。Host 沿自身阶段执行；唯一生产 `ComputeBackend` 实现是 CUDA。批接口检查 access、结果顺序或全部完成的 token；默认实现、CUDA 专门化和测试 fake 的目的各异。四种 EOS 的单块/批工厂共八个重载，生产走批入口，单块重载把一个绑定包装为 span，测试仍调用它。 | R1 只收敛“已选方法 → 阶数/调度标识”。CUDA 会把实参中的阶数、阶段描述和 token 对照冻结的启动计划；该一致性检查有独立的拒绝职责。K1 从下行的重复拓扑描述入手。测试便利的单块构造只作次选。保留 EOS 资源与初始化、代次、设备 ABI、批次完成和回滚。引力禁用、已请求但不支持、可用执行器分别有可观察行为。 [RKL 调用](../../src/driver/stages/DriverStages.h) · [单块转发](../../src/numerics/diffusion/DiffDispatch.h) · [设备阶段契约](../../src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp#L225-L244) · [批接口](../../src/driver/runtime/ComputeBackend.h#L342-L393) · [CUDA 工厂](../../src/cuda/runtime/CudaBackendFactory.cpp#L98-L177) · [状态契约](../../tests/host/driver/test_compute_backend.cpp) |
| **拓扑描述到 CUDA 存储** | 基线中的 `BackendTopologyBinding` 与 `CudaBlockBinding` 含相同的五个 Host 字段。启动与重网格各建一个向量并逐字段复制。 | K1 使两个入口直接借用中立绑定。Runtime 仍在激活候选树后取得 Hydro 面视图；缺省视图与显式开放面具有不同语义。设备事务负责资源、代次、完成和发布。实测见第 5 节。 [中立描述](../../src/driver/runtime/ComputeBackend.h#L102-L115) · [CUDA 批工厂](../../src/cuda/runtime/CudaBackend.h#L313-L328) · [启动](../../src/driver/stages/DriverStages.h#L572-L584) · [事务入口](../../src/cuda/runtime/control/CudaBackendStore.cpp#L353-L360) · [候选树生效顺序](../../src/driver/runtime/DriverRegrid.cpp#L225-L250) |
| **算例能力、Core 与 Studio** | `PreviewDomain` 按模型名列出已验证范围。执行路径、能力公告中的 Sod/CellularDet 特例、Studio profile 各保有部分同义信息。生产采样已显式传实际维数；按 `case_id` 猜维数的兼容重载仅被采样测试使用。部分老模型的字段、采样预算与二维方向限制仍是客户端可见协议。 | V1 先将旧重载的实际边界断言迁到显式维数入口，再删除它。随后只让已核准的 preview 域驱动执行和公告，Studio 从该可执行文件公告派生 profile；保留实际消费的协议字段、profile 身份、限制和未知算例不可预览的语义。新增注册只使算例可发现。单位证据与 Run 资格各自保留原所有者。 [能力与执行](../../src/api/preview/Preview.cpp) · [采样](../../src/api/preview/Sampling.h#L40-L81) · [测试调用](../../tests/api/preview/test_sampling_limits.cpp) · [Host 初值](../../studio/host/project.ts#L49-L56) · [能力就绪](../../studio/host/previewRunner.ts#L136-L172) · [Host profile](../../studio/host/previewProfile.ts) · [注册](../../src/core/problem/ProblemRegistry.h) |

数值叶子、布局和物理闭合以各模块原合同为准。AMR 到椭圆网格的适配会验证层级、handle、原生偏移和度量，CUDA 设备 EOS 需要独立内存所有权，公共 case 头为外部算例提供稳定入口，平台注解维持跨编译器布局。这些都有具体调用代价和失败模式。文件变短、接口数量下降或两个函数签名相似，均不足以决定合并。 [AMR/椭圆绑定](../../src/amr/elliptic/EllipticMeshAdapter.cpp) · [可移植布局](../../src/core/ArchPortability.h) · [公开 case 头](../../include/UserInterface.h) · [所有权](ImplementationOwnership.md)

### 各模块的核对重点

| 模块 | 后续改动的物理与工程边界 | 现有所有者 |
| --- | --- | --- |
| Hydro、重构和边界 | 先追踪面值、Riemann 通量和低密度可容许性，检查镜像或转发层是否复制判据。保持真实壁面、stage 时序、独立 Riemann/制造解、PPM 及修复预算。 | [InvariantDomainFlux.h](../../src/numerics/flux/InvariantDomainFlux.h) · [StageScheduler.h](../../src/driver/schedule/StageScheduler.h) · [PhysicalBoundaryHandler.cpp](../../src/physics/boundary/PhysicalBoundaryHandler.cpp) |
| 扩散、几何和应力 | 曲线基底、维数和度量属于几何，带物理系数的通量和稳定步长属于扩散。保持 RKL 收敛、热/粘性/组分独立通道、曲线应力和角动量通量。配置的大小写由 RuntimeParams 先规范化。几何 ID 与实际基底映射的重复实例可收敛，但须保留二者的用途。 | [RuntimeParams.h](../../src/core/config/RuntimeParams.h#L182-L186) · [GridGeometryView.h](../../src/numerics/curvilinear/GridGeometryView.h#L24-L75) · [DiffFunction.cpp](../../src/numerics/diffusion/DiffFunction.cpp) · [DiffusionAMRStages.h](../../src/numerics/diffusion/DiffusionAMRStages.h) |
| EOS、网络、NSE、ODE 和线代 | 共享自由能、插值、热源耦合和原系统残差。表加载/缓存、KLU 与 cuDSS 资源、批处理布局和生成代码有各自调用及生命周期。验收覆盖表边界、非法耦合、NSE/ODE 启停、热量/电荷闭合、因子失败和重试。 | [TabularFreeEnergy.h](../../src/physics/eos/tabular/TabularFreeEnergy.h) · [eosdispatch.cpp](../../src/physics/eos/eosdispatch.cpp) · [BurnThermodynamics.h](../../src/numerics/burnsolver/coupling/BurnThermodynamics.h) · [SparseResidual.h](../../src/numerics/linalg/SparseResidual.h) · [CuDssSparseSolver.cpp](../../src/cuda/microphysics/linalg/CuDssSparseSolver.cpp) |
| AMR、引力和椭圆求解 | 拓扑 lease、状态代次、保守场迁移、发布和回滚各有职责。区分几何、Poisson 离散/边界、求解执行器和施力/做功；仅在材料和拓扑生命周期相同的地方合并。覆盖无引力、外场、自引力、混合层和 fresh restart。 | [DriverRegrid.cpp](../../src/driver/runtime/DriverRegrid.cpp#L208-L328) · [GravityStage.cpp](../../src/driver/stages/GravityStage.cpp) · [CompositePoisson.cpp](../../src/numerics/elliptic/CompositePoisson.cpp) · [CompositeExecution.h](../../src/numerics/multigrid/CompositeExecution.h) · [P2 Poisson 设计](P2PoissonMultigrid.zh-CN.md) |
| 状态、IO 与 CLI/Studio | 公共 case 头、检查点科学身份、HDF5 字段和 Host/Renderer 请求身份均有实际消费者。构建、输入、输出和 checkpoint 的校验应由各自现有所有者负责。端到端覆盖活字段的正确归属、过期结果拒绝和重启一致性。 | [公开 case 头](../../include/README.md) · [CheckpointCompatibility.cpp](../../src/io/chk/CheckpointCompatibility.cpp) · [HDF5Writer.cpp](../../src/io/hdf5/HDF5Writer.cpp) · [配置 API](../../src/api/configuration/Configuration.cpp) · [Run 确认](../../studio/host/runPreparation.ts#L133-L165) |

保留 Host/Device 注解和确定的跨地址空间布局，保持 Linux/WSL2 与原生 Windows 各自的工具链、HDF5 ABI、进程/文件操作和 CUDA 运行库契约。平台代码优先聚在构建目标、Windows helper 或 Host 资源接口。检查 `CMakeCache`、编译命令、SASS/PTX 选择、显式 CUDA 拒绝与 `auto` 构造前回退。原生 Windows 的 GCC/UCRT64 与 MSVC/NVCC 分开验收。 [ArchPortability.h](../../src/core/ArchPortability.h) · [RuntimeProbe.cpp](../../src/driver/dispatch/capability/RuntimeProbe.cpp) · [平台支持](../releases/PlatformSupport.md) · [科学实现契约](CudaReleaseStandard.md)

单纯数学头也可能经 Host 组装引入整套运行配置。以 `DiffFlux.h` 的 Host 缓冲与诊断采样为例，产生二次实现会使两端物理公式分离。先看活跃消费者、编译闭包与设备内联边界，仅在测出扇出且有合适的既有 Host 所有者时再收窄。[面通量与 Host 组装](../../src/numerics/diffusion/DiffFlux.h) · [几何源项](../../src/numerics/integrator/HydroGeometryBinding.h)

## 2. 测试、CI 与 Studio

当前跟踪的 GitHub workflow 聚合 Tooling、CPU Release/KLU、Studio and Host。两个适用性判断都在作业内执行，未知路径和无法取得基线时会执行完整检查。CPU 的清单与 JUnit 核对是两道不同的检查，Studio 通过 `npm test` 唯一执行完整 Node/Host 清单，并检查 TAP、lint 与生产构建。workflow 使用显式 `bash`，因此管道中的失败会传递。低密度 runner 拒绝非空输出目录并在物理检查结束时写入 `PASS`。 [Workflow](../../.github/workflows/ci.yml#L19-L64) · [CPU 检查](../../.github/workflows/ci.yml#L157-L198) · [Studio 与汇总](../../.github/workflows/ci.yml#L309-L352) · [低密度入口](../../validation/low_density/run.py#L191-L200) · [写入完成标记](../../validation/low_density/run.py#L274-L284) · [GitHub shell 规则](https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-syntax#defaultsrunshell)

CUDA 配置有 139 项 CTest，其中 66 项为本次 CUDA 配置相对于 CPU/KLU 清单的新增项，只有 7 项有 `cuda` 标签，17 项允许返回 77 跳过。当前 workflow 没有真实 GPU job。cuDSS 的四项严格验证已有 `arch-check-cudss`，明确把设备不可用视为失败。Linux runner 同样没有实际覆盖六个 Windows 专用 Node 测试文件及 Electron 窗口。平台选择器本身已经有 Linux 和 win32 单测。 [CudaTests.cmake](../../cmake/tests/CudaTests.cmake#L157-L199) · [CUDA 标签](../../cmake/tests/CudaTests.cmake#L523-L536) · [CI 适用范围](../../.github/workflows/README.md) · [Studio 文件选择](../../studio/tests/run-platform.mjs#L9-L36) · [平台单测](../../studio/tests/test-platform-selection.test.ts)

**审查基线的 Studio 首轮完整测试有一项实测失败。** CMake 3.28.3 的 Unix Makefiles 用例中，第二次无修改构建额外调用了 `npm run build`，实际调用序列为 `ci, build, build`，预期为 `ci, build`。两轮定点复跑和第二次完整套件通过，根因待定位。依赖安装在源树内持锁共享，构建 stamp 是 build tree 局部的，Vite 产物为源树的 `studio/dist`。这个所有权组合也需要验证并发构建和安装失败时的产物一致性。现有测试检查并发安装次数，使用的是模拟 npm。另一个已观察到的问题是 TAP 工具把完整的单项失败报成 “empty or incomplete”，CI 仍拒绝该结果。 [增量构建用例](../../studio/tests/desktop-dependencies.test.ts#L59-L80) · [CMake 产物](../../cmake/studio/Studio.cmake#L37-L68) · [安装锁](../../cmake/studio/EnsureDependencies.cmake#L1-L19) · [TAP 分类](../../tools/check_ci_results.py#L113-L137)

**构建与测试版本已核实。** CPU 最低 CMake 3.22、CUDA 最低 3.25.2，均已包括 CTest 3.17 引入的 `--no-tests=error`。3.26 新增的是同一选项的环境变量 `CTEST_NO_TESTS_ACTION`。开发者测试与严格 cuDSS 入口沿用显式命令。 [构建要求](../guides/Build.md) · [严格 cuDSS 入口](../../cmake/tests/CudaTests.cmake) · [Kitware 3.17 发布说明](https://cmake.org/cmake/help/v3.17/release/3.17.html#ctest) · [Kitware 3.26 发布说明](https://cmake.org/cmake/help/v3.26/release/3.26.html#ctest)

### 按功能归并

基线 Tooling 有 33 个测试文件、628 个测试方法，已按架构/文档、构建与 CI、微物理、生成网络、资源、科学验证工具组织。Studio 有 104 个顶层 `.test.ts` 文件，Linux 选择器排除六个原生 Windows 文件。归并时以测试能发现的失败为单位，在现有位置用断言表、具名子测试或共享夹具保留清晰定位。 [Tooling 入口](../../tests/tooling/__main__.py) · [Studio 入口](../../studio/tests/run-platform.mjs)

| 功能 | 首批归并或删减范围 | 保留的见证 |
| --- | --- | --- |
| 文档、架构与 Tooling | 保留模块级目录。将同一检查器针对不同路径、已退役名字或相同错误输出的多个小用例归到具名参数表。逐条核实历史路径断言的现行用途。真实树检查各跑一次。 | 锚点、Unicode、非法路径，以及实际 include/owner/严格浮点边界。区别检查器的单测与扫描生产树的运行。 [文档测试](../../tests/tooling/architecture/test_documentation.py) · [架构测试](../../tests/tooling/architecture/test_audit_architecture.py) |
| CI 控制与报告 | 从 `test_ci_results.py` 的范围用例试点，共用一份路径与期望表，分别表达 CPU 和 Studio 的真实适用性。整合 YAML 中同义的读取/输出动作，保留现有检查名和 `CI required` 汇总。 | 真实 Git diff 的混合、删除、缺 ref、夹具及未知路径，CTest 清单/JUnit/TAP 的独立失败控制。单次运行中复用现有入口，避免再次调用已包含的 Host 子集或重复 typecheck。 [CI 范围测试](../../tests/tooling/build_tools/test_ci_results.py#L40-L113) · [现行流水线](../../.github/workflows/ci.yml) · [Studio scripts](../../studio/package.json) |
| CPU/GPU 数值与接口 | 先评估 math classification、compensated sum、fixed array fill 等小可执行目标是否可在同一后端共享测试目标或夹具。保留 CTest 中可单独定位的案例，测试供应商与资源要求一致才同组。 | 对照原始名称、断言、编译器/设备和失败路径。Host 和 Device 可复用期望数据，分别实跑各自编译产物。应用轨迹、原始参考、批次边界、没有 GPU 时的拒绝和严格 cuDSS 各保留能证明其功能的入口。 [Host 注册](../../cmake/tests/HostTests.cmake#L125-L158) · [CUDA 注册](../../cmake/tests/CudaTests.cmake) |
| Studio | 以配置与编辑、构建、Preview、Run/Restart、Plot、桌面生命周期为维护组。先从构建相关测试归并相同的 fixture、错误输入和期望。在现有 `npm test` 下收敛，继续用平台选择器。若改变文件层级，先核对发现规则和 Windows 专用清单，再一次迁移该组。 | 模拟 Build 的命令、身份与失败分支，真实 CMake 构建的失败恢复，日志的裁剪/序列，增量安装和真实 GUI 流各检查各自行为。Linux、Windows 和 GUI 的入口与证据对应。 [模拟 Build](../../studio/tests/host-build.test.ts) · [真实构建](../../studio/tests/host-build-real.test.ts) · [日志测试](../../studio/tests/host-build-log.test.ts) · [增量构建](../../studio/tests/desktop-dependencies.test.ts) |

删除条件是同一输入类型、执行层、失败模式和观测断言已由保留用例覆盖，或所测功能已退役且无现行消费者。每个归并提交临时列出旧用例到保留见证的对应，确认前后清单、适用性和失败退出一致。归并时保留各用例的适用性和跳过条件。同一资格组的条件应一致，要求实际 GPU 的资格验证必须把返回 77 的跳过识别为未通过。若缺少 cuDSS、原生 Windows 或真实桌面环境，先核对相应清单，相关见证的删减待同类实测通过后再接受。少量用例共用一份夹具即可时，直接在现有测试组内完成。

常规 PR 沿用 Tooling、CPU Release/KLU、Studio and Host 与单一 `CI required` 汇总。CPU 保留低密度应用矩阵，GPU 先接通受控真实设备及既有严格 cuDSS 入口，再决定纳入哪些门。实际桌面流程按平台执行打开项目、Preview、Run/Restart、Plot 和关闭时的进程回收。[CPU/CUDA 运行矩阵](../../validation/backend/verify_runtime_matrix.py) · [平台范围](../../.github/workflows/README.md) · [桌面流程](../guides/Studio.md)

Host 与 Renderer 已经共享配置协议校验。Run preparation 还执行本机资源检查和最终确认，前后验证保存文件、可执行文件与 checkpoint 身份。后续可以比对 `ConfigurationAdapter` 与 `RunPreparation` 中重复的 schema、registry 查询和响应验证，按同一身份和生命周期复用已有查询。确认动作现有的再次核对和 `--check-run` 独立退出契约直接参与验收。 [Host 配置适配](../../studio/host/configuration.ts#L19-L73) · [Run 查询与确认](../../studio/host/runPreparation.ts#L47-L100) · [确认时的二次校验](../../studio/host/runPreparation.ts#L133-L165)

## 3. 历史记录与文档层级

基线有 10,436 个跟踪文件和 272 篇 Markdown，其中 206 篇以 README 命名。路径包含 `/results/` 的 8,900 个文件约 85.1 MB（Git blob 大小），其中 563 个 JSON、58 篇 Markdown、24 个 H5、48 个 Python 脚本和 8 个 C++ 文件。`validation/archive/` 只有三项，主要体量分布于各科学模块的 `results/`。按项目现有 Markdown 解析器提取已跟踪页面之间的本地直链，得到 1,233 对方向性链接，45 篇位于结果目录外的页面指向结果目录。从两个根 README 出发，最深的可达页面最少需要六跳。链接检查的 0 错误仅确认目标存在和标题可达。 [Validation 入口](../../validation/README.md) · [现行选择器](../../tools/check_documentation.py#L12-L31)

### 清理前识别的三类调用

| 调用方 | 基线路径 | 迁移判据 |
| --- | --- | --- |
| Jeans 验证 | `gravity_box.py` 读取结果目录下的 `jens-short-contract.json`，并把该输入的哈希写入运行身份。 | 将契约移入重力验证的现行输入目录。路径迁移前后用相同字节和所有阈值，核对 runner 读入、有效维数与输入身份。 [Jeans 输入](../../validation/gravity/gravity_box.py#L142-L151) · [身份与出口](../../validation/gravity/gravity_box.py#L390-L408) |
| CPU/CUDA 运行矩阵 | `verify_runtime_matrix.py` 调用 `results/` 下的 Sedov 计时与动态 3D replay。 | 按调用把仍在用的 runner 和它的输入迁至模块目录。对已退役的入口同步删除调用与文档，再复核有关分组的枚举和启动。 [计时调用](../../validation/backend/verify_runtime_matrix.py#L65-L82) · [动态 3D 调用](../../validation/backend/verify_runtime_matrix.py#L119-L128) |
| 配置 API、Preview 和 Studio | `src/api/examples/` 的版本目录里有实际读取的 `.par`、schema、registry 和网格 JSON，例如 `sod-valid.par`、`sod-valid.json`、`registered-cases.json`。同时存在历史捕获与可再生示例。 | 将实际测试夹具纳入现有测试所有者，保留给用户可运行的最少示例。变更路径时同步更新 CTest 和 Node 引用，覆盖加载、错误响应、稳定 schema 与真实 fixture 的身份。 [Host 注册](../../cmake/tests/HostTests.cmake#L69-L108) · [Studio 配置测试](../../studio/tests/configuration-contract.test.ts) · [网格夹具读取](../../studio/tests/amr-native-volume.test.ts) |

以实际消费者决定去留。先从 CMake、CI、测试、验证脚本、案例清单和文档查字面引用，再查动态拼接、目录枚举、glob、LFS、安装与发布打包。保留现行格式、锁文件、可重现输入、独立基准和许可证。活跃的 JSON、HDF5 fixture 和运行生成的 JUnit/TAP/报告仍由程序消费。只为旧运行留存的日志、参数副本、批次索引、重复结果和过期实验目录可在迁移消费者后直接从源码树删除。用现有 release tag 或 DOI 指向适用版本。

实际工作树另有 `.gitignore` 排除的旧推进材料。本轮以 Git 树为统计口径。项目本地入口若还引用过期阶段或目录，应在迁移后缩短为到现行契约和执行计划的直接路径。 [忽略规则](../../.gitignore#L53-L56)

### 收敛为少量入口与正文

- 根 README 的现行语言入口直达现有构建/运行、Studio、参数参考与校验。构建选项及依赖以 Build 为准，操作步骤以 Studio 指南为准，删除其余地方的整段复写。 [根 README](../../README.md) · [构建指南](../guides/Build.md) · [Studio 指南](../guides/Studio.md)
- 开发文档以实现所有权和测试/验证入口为主，独立保留具有实际维护职责的 API 协议、数值推导和平台合同。把反复互引的目录 README 收进所属章节。发布入口记录当前平台声明并使用既有版本链接。 [开发入口](README.md) · [实现所有权](ImplementationOwnership.md) · [平台说明](../releases/PlatformSupport.md)
- 验证结果集中到一至两份可读 Markdown。首选在 Validation 入口集中按 Hydro、扩散、EOS/燃烧、AMR/引力、IO/restart、平台各章记录必要的检查、运行命令、参考、物理终点、指标、原有阈值、实测范围和例外。篇幅确有需要时把版本验收另置一份。合并旧记录时只提取支撑现行声明或解释失败所必需的数据，标注源版本、配置、后端和证据身份。 [校验与结果内容要求](CudaReleaseStandard.md)
- 直接入口以可完成的任务组织。验收时从根 README 实走构建、短案例和 Studio 三条路径，并核对有关章节能直达其输入、命令和接受条件。对保留页面再跑本地链接和锚点检查。将开发文档的逐文件白名单改为与最终目录职责相符的规则。 [文档选择](../../tools/check_documentation.py#L12-L31)

## 4. 构建与链接的实际顺序

| 优先级 | 审查结论 | 下一步 | 源码依据 |
| --- | --- | --- | --- |
| 高 | **B1 已修复。** 审查基线中，GNU Release 生成的实际命令覆盖了调用方的优化和主机指令集，部分 NVCC 目标也追加了本机主机指令集。 | 第 5 节记录修复前后的生产编译、链接选项与严格浮点实测。 | [Release 配置](../../cmake/project/BuildOptions.cmake#L23-L61) · [CUDA 对象编译](../../cmake/cuda/CudaBackend.cmake#L163-L179) · [严格浮点与链接](../../cmake/project/Application.cmake#L139-L165) |
| 高 | **B2 已修复。** 基线中的 `arch_math_classification` 和 `arch_sparse_residual` 经公共合同继承运行身份库和 SuiteSparse。 | 两个数学目标现在各自只需编译和链接。真正读取 KLU 头或生成运行身份的目标显式取得所需库。共享布局宏和严格浮点仍由公共合同统一定义，增量重编和真实链接见第 5 节。 | [公共编译目标](../../cmake/project/Application.cmake#L167-L181) · [KLU 链接](../../cmake/dependencies/Dependencies.cmake#L150-L160) · [Host 测试注册](../../cmake/tests/HostTests.cmake#L137-L160) |

当前顶层 CMake 先设选项并定义应用/共享合同与 Host 测试，再加入可选 CUDA；发现和连接依赖后配置平台、Studio 和构建身份，最后登记依赖身份的 I/O 测试。现有 Ninja 图中，CUDA 完成 stamp 实际依赖 `libarch_cuda_backend.a`，分派完成 stamp 实际依赖 `libarch_solver_dispatch.a`。route 之间的部分目标级边仅落在 order-only phony 节点。Ninja 的重型编译/link pool 与文件 stamp 各自有职责。 [顶层顺序](../../CMakeLists.txt#L6-L40) · [Pool 和 barrier](../../cmake/cuda/CudaBackend.cmake#L111-L154) · [完成边](../../cmake/cuda/CudaBackend.cmake#L441-L460) · [CMake 依赖语义](https://cmake.org/cmake/help/latest/command/add_dependencies.html)

1. **配置、生成、构建分别检查。** 由现有准备入口选定编译器、ABI、目标图像和库。配置时确定严格 FP/能力定义与登记后端，生成网络注册/身份文件及其依赖。构建图让窄数学目标只消费实际依赖，再按生产链形成 CPU 或 CUDA 运行/分派和 `ARCH`。IO 测试在依赖齐备的现有入口注册。Release 编译选项已在 B1 验收。B2 已核实两个纯数学目标及其原先继承的库各自的真实消费者。
2. **分辨语义依赖和资源限流。** 生成器的输出用现有文件边声明，实际链接用目标依赖。保留经证据支持的重型编译/链接限流、CUDA 完成边和非 Ninja 路径。只在 `ninja -t query`、生成文件和现有内存护栏核实后更动相应顺序。对照干净配置、无改动重建、代表性单源重编与必要的真实链接，记录哪些目标执行、峰值内存和最终产物。 [Ninja pool](https://cmake.org/cmake/help/latest/prop_tgt/JOB_POOL_COMPILE.html) · [网络生成](../../cmake/CustomNetworks.cmake) · [构建身份](../../cmake/project/BuildIdentity.cmake)
3. **Studio 后接可选构建。** 保持 Core-only 入口独立。运行时和打包消费对应的 Studio 产物。先定位 Make 的无修改重建，再核查同一源码树两个 build 目录的 stamp 和共享 `dist` 是否发生竞态，以实测决定最小调整。B2 已将 `output/` 的创建归给实际运行的写入方，分别验证了配置阶段和一步 Sod 输出。 [Studio 构建](../../cmake/studio/Studio.cmake#L37-L81) · [运行目录创建](../../src/main.cpp#L64-L79)

## 5. 分阶段执行与交叉任务

这一张表决定实施顺序。每项先确认真实消费者，再对一个职责做最小提交，凭右栏的失败见证和正常入口验收。带条件的事项可记录证据后关闭。实现以当前根工作树候选为准。同一改动连续两次修正仍无法验收时，先评估回退，重新核对任务目标、总体约束与失败证据，再选择修法。

| 任务 | 前置 | 唯一写入范围与交付 | 接受条件 |
| --- | --- | --- | --- |
| A0 工作树（已完成） | 计划复核 | 在原位置把 `main` 交给根目录，迁入工程与 MPI 两份计划，更新本地入口，核验后退役 `d7a6`。 | 根目录、远端 SHA、计划字节和 LFS 输入一致；新生成的本地构建配置指向根目录。操作实绩见第 7 节。 |
| A1 基线与扩展演练（已完成） | A0 | 仅在本计划记录受影响候选、直接消费者与构建/数值见证。用现有扩散方法、生成网络、已核准算例推演各新增一项，并就现有 CPU/CUDA 记录执行接口差别。 | 每条链列出变化点、事实所有者与剩余的必要适配；标明最小变更、可独立失败的旧测试和可用平台。此项允许把下列候选留置。 |
| B1 编译选项（已完成） | A1 | C++ 和 CUDA 使用调用方的 Release 选项，CPU CI 显式选择本机调优。 | 生产源文件的实际编译命令已前后对照，主机和设备严格浮点已通过定向数值验证。实绩见本节 B1。 |
| B2 构建依赖（已完成） | B1 | 公共合同负责能力宏与浮点。I/O 和 KLU 消费者声明直接依赖，私有验证夹具跟随真实对象的链接需求。 | 已对照 Ninja 图、编译器依赖、增量重建与最终链接，复核重型任务池和运行输出。CPU、CUDA 与 WSL 资源实绩见本节 B2。 |
| R1 数值调度试点（已完成） | A1 | `DriverStages.h` 与现有扩散适配。只调整 RKL 方法选择，保留数值体、禁用与不一致拒绝。 | 单块、多块、CPU/CUDA、独立收敛、阶段 repair/reflux、曲线守恒及相关续算仍达原阈值；设备拒绝不匹配的阶段，输出诊断与实际方法一致。 |
| E1 EOS 解析（已完成） | A1 | EOS 名称/表维数映射的现有所有者及三个调用入口。先收敛映射，再独立决定单请求读表复用。 | 理想/Helm 和表 3D/4D、缺表/错 rank、禁止的热物理耦合、指纹与替换源的行为可从预览、Setup、Run 分别核验。 |
| P1 启动契约（已完成） | A1 | 配对修改 `SolverDispatch`、Run 预检适配与必要的边界身份调用；另一小步处置 Driver 的必填输入。 | 同一输入的 Run 检查与演化解析相符。CLI 保留输出前拒绝、预检无网格无推进、错误后作用域恢复；restart 的回调身份和后端回退时序可核。 |
| V1 算例预览（已完成） | A1 | Core Preview 的支持域、采样调用及采样测试。需要时在本项更新 Host 运行时的 profile 消费与对应 Node 夹具。 | 保留取得可执行文件能力前的 Host 初始 profile 与纯 Node 夹具。实际公告与 CPU preview 对既有模型的维数、几何、方向、字段和预算相符。逐项保留轴/形状/总量越界的拒绝和旧 profile 身份。已注册但未获准的模型可发现、不可预览。 |
| K1 拓扑绑定（已完成） | A1；与 R1 共用 DriverStages 时逐项交接 | 在现有 CUDA 构造/事务入口及直接调用方试用中立绑定，删除两次同字段转换。先核验公开头和编译/链接边界；其余单块重载和宽接口按实际收益留置。 | 实跑初建、单/多块、原生壁面与开放面、候选拓扑新子块、旧代次拒绝、失败回滚及成功发布。保持存储寿命、GPU 完成见证和 CPU-only 构建；MPI 继续由独立计划处理。 |
| T1 Tooling（已完成） | A1 | 范围与报告工具、架构与文档检查器的对应测试。 | 同义断言可按表归并；混合/删除/未知路径、实际 Git diff、报告失败与不完整分别能被识别。 |
| T2 原生测试（已完成） | B2 | `cmake/tests/` 与相应小型 CPU/GPU 测试。 | 比较清单和可区分的失败；保留 provider、适用平台、跳过语义及独立科学参考。 |
| S1 Studio 构建与测试（已完成） | A1 | `cmake/studio/`、Node 测试入口及构建功能组。 | Ninja/Make 的无变更重建、并发安装、锁文件变化、失败恢复实测；真实桌面和原生 Windows 保留自己的见证。 |
| C1 CI 控制流（已完成） | T1、T2、S1；本批 D1 中已排入交付且影响 CI 的夹具或 runner 迁移 | 工作流及其入口说明。 | 保持现有总门、范围和非空结果，真实 GPU 资格与日常 CPU/Studio 的证据可分别追溯。 |
| D1 历史与文档（已完成） | A1；改文档选择规则须经 T1 交接，活输入须经消费模块验收 | 逐模块迁移仍有调用的夹具和 runner，删除已退役记录，维护一至两份验证正文。 | Jeans/replay/API 夹具应实际读入，测试文件与发布输入可追溯；从根 README 可直达构建、运行和 Studio。 |

A1 后可并行盘点各条线。共用 `Preview.cpp` 时由 E1 先交给 V1，涉及同一预检文件时由 E1 先交给 P1，P1 与 R1/K1 可能共用 Driver 或设备绑定；这些文件分批交接。B2 的直接链接已验收，T2 可据此按功能核对测试声明。S1 负责 Studio 构建组，V1 负责预览组。D1 先查引用，实际迁移等待用例所有者。测试放在固定候选及各自产物目录；同一源树上会影响构建配置、`studio/dist` 或资源护栏的实跑串行。B1 已在本机核对两端的严格浮点设置，R1/K1 继续按各自的数值条件验收。D1 后续若再迁移 CI 活输入，按该变更重新运行 C1。最后从日常根目录用同一候选验证受影响的组合。

### A1 根目录基线与扩展演练（已完成）

2026-12-03 在根目录固定 `v1.4.1 / 2e05e66e3`。CPU Release 使用 GCC 12.4、OpenMP 和 KLU；CUDA Release 使用 NVCC 12.3、同一主机编译器、SM86、RTX 3060 Ti，关闭 KLU/cuDSS。两份默认 CTest 清单分别有 74、139 项。与迁移前逐名核对，标签、跳过返回码、串行/资源锁与显式测试依赖也一致。A1 将扩展的改动范围与可观测行为登记如下，生成网络的额外构建单独计数。

| 扩展演练 | 实际要改的所有者与可复用边界 | 本轮见证及以后何时扩大验证 |
| --- | --- | --- |
| **扩散方法，以 RKL2 为例** | 输入名与已解析 ID 来自策略注册；CFL 和步进分别选阶，单块再分派。调度器拥有阶段与时刻，`DiffFunction` 拥有系数。设备把阶段与冻结的方法核对，checkpoint 继续记录规范名称。R1 应先去掉重复的选阶，继续独立校验设备收到的阶段。 | 根目录实跑 `resolved_execution_plan`、`rkl_repair_weights`、`cuda_policy_resolution`。改数值路径后才运行成组应用终点。原扩散序列中 RKL1 验有界、L∞ 误差与漂移，RKL2 验最后一对分辨率的 L1 收敛率至少 1.8、平均漂移至多 10⁻¹²；另验 CPU/GPU 同终点。 [注册](../../src/driver/dispatch/PolicyDescriptor.h) · [调度](../../src/driver/schedule/StageScheduler.h) · [独立扩散验收](../../validation/README.zh-CN.md#扩散) |
| **生成网络，以 `custom:nse_alpha` 为例** | 用项目现有配方和 pynucastro 2.12.0 在临时目录生成 2 核种、2 反应的包。`network.cmake` 与 manifest 驱动注册、CPU 类型和具备设备能力的 CUDA 编译目标。同一提交、相同 CUDA 配置仅增加该包，注册清单新增两个测试。内置网络另有编译清单。生成网络数值 ID 按发现顺序分配；在配置身份及 restart 入口应沿用规范名称和既有来源身份。 | 已实际运行 Host 的 `generated_nse_nse_alpha` 与设备上的 `cuda_generated_math_nse_alpha`。现有 Tooling 夹具也通过旧包兼容和错配拒绝检查。普通新增包沿用生成机制，不需要手工扩充核心 enum；本轮见证限于该双核种网络的详细平衡/NSE 与 Host/Device 数学，生产烧核完整轨迹和 cuDSS 各用原资格入口。 [配方](../../validation/network/inputs/nse_alpha.py) · [发现与筛选](../../cmake/CustomNetworks.cmake) · [Host 参考](../../tests/host/network/test_generated_nse_network.cpp) · [Device 数学](../../tests/cuda/generated/test_generated_network_math.cu) |
| **预览算例，以 Gaussian 为例** | 算例注册提供 `Setup/Init`，Core 的已核准预览域规定维数/几何，能力公告输出逐维采样限制。Host 启动时有本地 profile 初值；取得已构建二进制的指纹和模型能力后，Gaussian 的三个维数按通用规则形成三个 profile。新增已获准算例应只声明一次支持域，由执行与公告消费；普通注册仍可仅提供发现。 | `preview_sampling_limits` 在根目录通过，覆盖显式维数与超限拒绝。Node 24.21.0 的 `host-preview-discovery.test.ts` 三项通过，包含 Gaussian 三个 profile 和非法三维预算。Node 使用夹具；V1 实施后用真实 `--preview` 与 `--preview-amr` 对照模型公告、坐标和输出。 [Gaussian](../../simulation/GaussianPulse/Gaussian.cpp) · [能力消费](../../studio/host/previewRunner.ts#L136-L172) · [Host 夹具](../../studio/tests/host-preview-discovery.test.ts) · [真实初态验收](../../tests/api/preview/test_full_model_preview.py) |
| **增加执行提供方时的边界** | 现行 CPU 在 Host 阶段执行，CUDA 安装资源所有者。K1 可先共用五字段的 Host 拓扑描述；设备内存、完成 token、存储代次、回滚和退休 fence 仍由各自阶段或资源所有者控制。新提供方只有在真实调用需要时才接入这些契约。 | 当前 GCC 的五字段类型见证与两条复制链已定位。`cuda_math_classification` 和设备策略检查通过。K1 改动前后需实跑存储生命周期及重网格事务的失败与成功路径；本次未把这两项重型运行计入覆盖。 [设备生命周期](../../tests/cuda/runtime/test_cuda_store_lifecycle.cpp) · [重网格事务](../../tests/cuda/amr/test_cuda_regrid_transaction.cpp) |

A1 共实跑默认 CPU 3 项、默认 CUDA 2 项、生成网络专用配置 2 项、Node 3 项和 Tooling 1 项，均通过且零跳过。`resolved_execution_plan` 在 A0 也运行过。上述范围不含完整应用轨迹、Windows 或 Electron。A1 当时复现了 B1 的编译标志问题，也在根目录 Ninja 图中确认了 B2 两个数学目标对 `arch_run_identity` 和 KLU 的间接链接。修复结果分别见下文。本机的配置日志、CTest 清单、JUnit 与 TAP 位于 `/tmp/arch-root-review.NzUpuxam`，持久可复核的判断与阈值记录在本节。

### B1 Release 编译选项（已完成）

2026-12-03 在根目录 `main` 的 `2e05e66e3` 加本次改动上验收。C++ 和 CUDA 分别使用工具链或调用方提供的 Release 选项。NVCC 的主机指令集通过 `-Xcompiler` 传入，设备代码映像由 `CMAKE_CUDA_ARCHITECTURES` 选择。日常的 `build-cpu` 与 `build-cuda` 重新配置并编译下表的生产对象，实际命令均使用工具链默认的 `-O3 -DNDEBUG`。CPU CI 显式选择 `-march=native`，本机另按该作业参数编译了 `src/main.cpp`，生成对应对象文件。

| 生产源文件与工具链 | 修复前实际编译 | 相同调用参数下的修复结果 |
| --- | --- | --- |
| `src/main.cpp`，GCC 12.4，CPU/KLU/OpenMP | CMake 缓存接受 `-O2 -march=x86-64-v2 -DNDEBUG -DARCH_B1_CXX=1`，编译器收到 `-O3 -march=native -DNDEBUG`。 | 实际编译命令完整保留这四个选项，随后应用 `-fno-fast-math -fno-math-errno -ffp-contract=off`。 |
| `src/cuda/common/GridMetricsCache.cu`，NVCC 12.3.107 / GCC 12.4，RTX 3060 Ti，SM86，关闭 KLU/cuDSS | NVCC 收到 `-O1 -Xcompiler=-march=x86-64-v2 -DNDEBUG -DARCH_B1_CUDA=1`，随后目标追加 `-Xcompiler=-march=native`。 | 实际编译命令完整保留这四个选项，主机指令集为 `x86-64-v2`。设备参数为 `--fmad=false --ftz=false --prec-div=true --prec-sqrt=true`。对象中同时包含 SM86 机器码与 PTX。 |

在表中的自定义配置下，两个生产对象通过 `CCACHE_DISABLE=1 cmake --build <构建目录> --verbose --target <对象目标>` 在修改前后各编译一次。逐项对照 CPU 配置的 315 条、CUDA 配置的 330 条生成编译命令，仅发现预期的 Release 选项和主机指令集差异。完整应用 `ARCH` 的最终链接只检查了两份 Ninja 生成命令，均保留主机严格浮点和 LTO。CPU 和 GPU 各实际链接并运行三个数值目标，覆盖 `math_classification`、`compensated_sum` 和 `ppm_limiter_math` 及其 CUDA 对应项。六项全部通过，零跳过。

另用调用方的 `-ffast-math -ffp-contract=fast` 和相反的四个 NVCC 设备选项重建相同的生产对象和数值目标。NVCC 的 `-v` 输出显示主机编译器最后采用 `-fno-fast-math -fno-math-errno -ffp-contract=off`，设备编译器采用 `-ftz=0 -prec_div=1 -prec_sqrt=1 -fmad=0`。同一组六项再次通过，覆盖有限值、次正规数、抵消后的残差和 PPM 比较。绕开目标浮点设置直接用 fast-math 编译补偿求和时，现有源码检查按预期拒绝。新增的构建回归在旧模块上因调用方宏丢失而失败，修复后构建配置测试组 9/9 通过。另有 CI 结果与范围测试 23/23、CUDA 映像配置测试 4/4 通过。

DeepSeek 复核了选项归属和冲突验证方法。Gemini 4 Carbon High 复读了验收记录。其网关对原样返回的文本误报数字变化，本机还原并核对字节后，采纳了区分对象编译、应用链接与每轮测试次数的审阅意见。

上述数值实测来自 WSL Ubuntu。实际编译日志、CTest 输出和 JUnit 保存在本机临时目录 `/tmp/arch-b1-release.bslQFa6u`，冲突选项复测在其 `conflict/` 子目录。调用方配置示例见[构建指南](../guides/Build.zh-CN.md#optimization-compilers-and-target-gpus)。

### B2 构建依赖与 WSL 内存（已完成）

2026-12-03 在根目录 `main` 的 `2e05e66e3` 加 B1、B2 工作树改动上验收。`arch_build_contract` 统一提供能力宏、生成注册头及编译和链接所需的严格浮点选项。I/O 代码通过 `arch_run_identity` 生成运行身份。读取 `SparseWrap.h` 或实例化 KLU 的目标通过 `arch_klu` 取得当前 SuiteSparse 包导出的头文件及链接库。CUDA/KLU 配置下，按真实编译命令逐一预处理 331 个项目编译单元，其中 15 个目标的 19 个编译单元读取了 `klu.h`。[目标声明](../../cmake/project/Application.cmake#L112-L119) · [KLU 包选择](../../cmake/dependencies/Dependencies.cmake#L97-L160)

| 核对项 | 实测结果 |
| --- | --- |
| 两个纯数学目标 | CPU/KLU 下，`ninja -t commands` 显示 `arch_math_classification` 和 `arch_sparse_residual` 的构建图各从 104 条命令减至 2 条，即一次编译和一次链接。实际干净构建只执行这四条命令。`ninja -t deps` 中每个对象的 230 个依赖项前后逐项相同。 |
| 增量与编译顺序 | 在独立源码副本上，无修改重建执行 0 条命令。分别修改稀疏残差的测试源码和它使用的头文件，每次仅重编、重链该目标。仅触动运行身份的实现后，两个数学目标都无需重建。CUDA 后端及分派的完成标记仍分别依赖真实静态库，深度为 1 的重型池在前后两份图中都分配给 203 条边。 |
| CPU 链接与运行 | GCC 12.4、Release、OpenMP、源码构建的 KLU 配置下，两项数学测试及七项直接消费者和对照测试全部通过，包括 161 方程 KLU、运行身份、绘图发布和 checkpoint。关闭 KLU 后两项数学测试通过。使用本机安装的 SuiteSparse 7.13.0 并关闭依赖抓取后，用 Ninja 和 Unix Makefiles 分别编译、链接并通过两项数学测试及 161 方程回归。`BUILD_TESTING=OFF` 配置的应用链接命令也保留了已安装的 KLU 和运行身份库。 |
| 哪些消费者需要这条边 | 真实 DriverIO 夹具编译、链接并完成 HDF5 checkpoint 写入和恢复，运行身份库同时进入其链接与新鲜度检查。重力夹具复用相同的 CTest 链接入口，不依赖该库，实际完成网格细化和粗化。单独从 I/O 夹具、稀疏回归的链接命令移除各自所需库，链接器分别报告 `new_run_identity`、`klu_defaults` 等未定义符号。两份旧夹具也补上了实际使用的边界类定义，并按编译器结果替换了清单中已删除的几何头。[夹具构建](../../tools/validation_fixture_build.py) · [I/O 入口](../../validation/io/run_driver_checkpoint_geometry.py) |
| CUDA 与严格浮点 | NVCC 12.3.107、GCC 12.4、SM86、RTX 3060 Ti，开启 KLU、关闭 cuDSS。实际编译、链接并运行两项主机测试及三项设备测试，设备覆盖浮点分类、生产网格度量缓存和策略解析。五项全部通过，零跳过。CPU 与 CUDA 配置的 315、426 条生成编译命令逐项对照，能力宏、优化、IPO 和严格浮点选项一致。完整 CUDA 应用检查到生成的最终链接命令，含 KLU、运行身份库和严格浮点。本轮平台实测限于 WSL，cuDSS 运行资格沿用独立验收。 |
| 配置与运行输出 | 在干净的临时源码目录配置并构建上述数学目标，`output/` 保持不存在。CPU 生产 `ARCH` 完成最终链接，在全新工作目录运行一步 Sod 后按参数创建 `output/sod_standard/`，写出日志、绘图和 checkpoint。终点 `step=1`、`t=1.32055e-03`，进程正常退出。[应用写入入口](../../src/main.cpp#L64-L79) |

实际的 GCC 稀疏残差编译命令带有 `-DARCH_HAS_KLU=1 -fno-fast-math -fno-math-errno -ffp-contract=off`。NVCC 实编 `GridMetricsCache.cu` 时把相同的主机浮点选项交给 `-Xcompiler`，并使用 `--fmad=false --ftz=false --prec-div=true --prec-sqrt=true`。

WSL 分配约 7.71 GiB 内存。按开始时约 6.7 GiB 的可用内存，使用 `--parallel 1`，CUDA 重型池设为 1。已有护栏每 0.25 秒采样，启用 PSI 检查，最低可用内存设为 2 GiB，允许的 swap 增量设为 0。CPU 应用本次构建含最终 LTO 链接，采样到的作业进程树 RSS 之和峰值约 3.75 GiB，同期 WSL 最低可用内存约 5.50 GiB。构建前后系统累计 swap 页换入、换出均为 0。[按本机内存选择并发](../guides/Build.zh-CN.md#parallel-compilation-and-memory)

根目录的 `build-cpu` 与 `build-cuda` 均已重新配置。日常清单仍为 74 项（CPU/KLU）和 139 项（CUDA 关闭 KLU），分别重跑两项和五项定向测试，全部通过。独立的 CUDA/KLU 配置有 140 项。修复前后同配置的名称、标签、跳过码、资源锁及测试间依赖逐项相同。

全量 Tooling 首次使用的 `work` 环境缺少 Linux `pidfd` 接口。改用项目约定的 `/usr/bin/python3` 后，630 项全部通过，零跳过。两份科学夹具在 `work` 环境中通过。架构审计通过，文档检查覆盖 272 篇现行页面、2,630 个本地目标，另逐项核对本计划的 160 个本地链接及源码行号。DeepSeek 独立复核了共享布局、静态库传播和验证方法，Gemini 4 Carbon High 复读了 B2 的冻结验收摘要。配置、实际命令、图对照、JUnit 和资源日志存于本机临时目录 `/tmp/arch-b2-links.JteXrNmZ`。

### R1、E1、P1、V1 联合实施与验收（已完成）

2026-12-03 在根工作树的 `2e05e66e3` 和已验收的 B1/B2 上实施。R1 与 P1 在 Driver 启动处交接，E1 先完成 EOS 段，V1 再接手 Preview。数值、配置和协议的独立见证如下。

| 任务 | 实现边界 | 本机实测 |
| --- | --- | --- |
| R1 扩散调度 | 启动时把已解析的扩散 ID 转成一个可选 RKL 方法。该转换只依赖执行计划值类型和调度器，CPU 与 CUDA 的可用性仍由预检分别判断。CFL、两个扩散半步、单块、多块和诊断共用该值。调度器拥有阶段顺序，各执行路径仍负责自己的 halo、修复、reflux 和结果发布。退役两个仅转发固定阶数的积分器头，原独立衰减测试显式选择 RKL2。 | CPU 的六个 64、128、256 格解析输入均到达 `t=0.1`。RKL1 最大 L∞ 误差为 5.1474×10⁻⁶，RKL2 最后一对 L1 收敛阶为 1.999917，六项最大平均漂移为 1.11×10⁻¹⁶。步数及各项指标与 B2 基线相同。柱面 RKL1、球面二维耦合 RKL2 在第 2、5 步通过物理体积守恒检查。单叶两种阶与基线逐元相同，重网格后和终端 checkpoint 分别恢复至第 4 步，与连续轨迹最大差为 0。 |
| E1 EOS 解析 | 一个注册解析规则服务于演化、Setup 和 Preview。配置适配在 EOS 的实现文件中完成，执行预检在自己的调用栈内复用表信息。共享 EOS 模板头直接依赖配置类型的所有者。 | 理想气体、Helmholtz、3D/4D 表分别运行真实 Preview、Setup、Run 预检及一步 Sod。四类各 21 个 checkpoint 数据集与 B2 逐项相同，源指纹与各自 Preview 相符。30 项应用检查覆盖同路径替换、缺表、错 rank、平衡源与动力学燃烧冲突、热导及弱反应对电子诊断的要求。对同一 4D 预检的未插桩 ELF 用 GDB 计数，`inspect_tabular_source` 的调用由 2 次减至 1 次。 |
| P1 启动契约 | Run 预检和演化共用边界身份值。两个入口各自持有回调作用域，CLI 仍在写输出前拒绝无效边界。Driver 和三种积分器使用必填的预检对象和启动顺序引用，阶段共享状态的寿命由运行方管理。 | 异常展开后外层边界恢复。缺少模型回调时 CLI 在创建输出目录和日志前拒绝，Run 预检不写文件。CPU-only 构建中，`auto` 的正常和无效设备序号均记录 CPU 回退并完成一步，显式 CUDA 在构造网格前拒绝。物理、引力与 case 摘要和 B2 一致，读取 B2 的旧 checkpoint 续至第 2 步，两次输出各 12 个数组逐元相同。只改 case 摘要即触发身份不符拒绝。 |
| V1 算例预览 | 算例注册表负责发现，Core 的核准表决定哪些算例可做场和 AMR 预览，也驱动能力公告。采样取配置解析出的维数。Studio 保留启动 profile 和旧 ID，就绪后按已验证二进制的公告选择预算，并检查晚到的查询仍对应当前构建。 | 16 个已核准模型派生出 28 个维数 profile。Sod 和 CellularDet 的字段、顺序、方向及预算保留。公告新增按几何给出的字段数，二维柱坐标实际返回 8 个字段，二维笛卡尔与球坐标返回 7 个。受控查询在旧构建延迟成功和延迟失败两种情况下均不会覆盖新 profile。额外注册一个具有完整配置声明的算例后，它能被发现，两种预览均在 Setup 前以 `UNSUPPORTED_PREVIEW` 拒绝。 |

**构建边界**　B2 已编译的 CPU 对象中，63 个读到策略注册头，4 个读到 Driver 模板。EOS 分派头改为直接引入配置类型定义后，独立 GCC 探针的去重输入从 416 降至 368。按根目录 CUDA 构建的编译数据库和源码引号 include 闭包估算，共享阶段头涉及 330 个项目编译单元中的 16 个，分布于 12 个目标。这份配置关闭 KLU。设备扩散内核从该头取得与 Host 相同的单元更新公式，保留了这条依赖。CUDA 运行入口起初没有完整应用或后端库，仅烧核部分就实证缺少 12 个专化对象；首次补齐生产程序与四个验证目标的 142 个 Ninja 步骤包含这些缺件和链接。R1 两处阶段转发的最终调整在复用的 CPU 构建中实际重编 12 个对象。V1 公告调整仅重编 Preview 和构建身份对象；最后将 RKL 映射从 CPU 绑定移到中立的值类型转换后，CPU 实际重编 3 个积分器绑定、2 个相关测试对象和构建身份对象。

**设备与重启验收**　使用同一个 CUDA Release 程序分别选择 CPU 和 RTX 3060 Ti。RKL1/RKL2 在 64、128、256 格的六个算例均到达 `t=0.1`，两端 RKL2 最后一对 L1 收敛阶都是 1.999917。第 1、2、5、10 步共 24 次逐字段比较，最大绝对差为 0。另用生产入口在单叶上分别执行 RKL1 和 RKL2 两步。两次显式 CUDA 均选中设备 0，密度、三个动量分量、总能量与组分密度共六个字段与 CPU 的最大绝对差、最大相对差均为 0。曲面 AMR 每例在第 2、5 步比较，第 0、1 两级的 6 个柱面、40 个球面叶块均通过原物理体积守恒预算，柱面最大绝对差为 0，球面为 2.53×10⁻²⁹ 以内。从重网格后的第 2 步及终端第 3 步 checkpoint 重新启动至第 4 步，两种来源和两种执行后端的 8 条续算路线，加上一项连续轨迹对照，9 次比较的最大绝对差均为 0。

P1 的设备 0 在自动选择和显式 CUDA 下均通过预检并完成一步 Sod，checkpoint 中 12 个状态和拓扑数据集一致。设备序号 2147483647 时，自动模式记录原因并在 CPU 上完成一步；显式 CUDA 在构造网格前返回预检所报的设备不可用原因。三项独立设备 CTest 全部通过，涵盖 RKL Host/Device 对照、策略解析、三块扩散和错阶拒绝。CPU 定向 CTest 最终 22 项全部通过，另跑低密度检查和真实引力运行夹具。已注册但未经预览核准的算例使用额外对象链接到隔离的真实 CLI 验证。

CPU 使用 GCC 12.4、Release、OpenMP 和 KLU。CUDA 使用 NVCC 12.3、SM86 和 RTX 3060 Ti，关闭 KLU/cuDSS。实际 C++ 命令含 `-fno-fast-math -fno-math-errno -ffp-contract=off`，NVCC 命令含上述 Host 选项和 `--fmad=false --ftz=false --prec-div=true --prec-sqrt=true`。Linux Node 的 9 个相关测试文件共 48 项通过，零跳过；Studio 类型检查和 lint 通过。Tooling 的 630 项在系统 Python 下全部通过。架构审计通过，文档检查覆盖 272 篇现行文档和 2,628 个本地目标。

DeepSeek 独立复核了四条调用链及其失败条件，Gemini 4 Carbon High 独立复读了四项的实施和验收摘要。两份意见分别与源码、CLI 和测试结果核对。

根工作树保持在 `main / 2e05e66e3`，CPU 复用 B2 已编译对象所在的构建目录，CUDA 使用根目录 `build-cuda`。最终 CPU、CUDA 可执行文件的 SHA-256 分别为 `2f76b0a61b1a772d9357ea17d310cfa3ef6f8e67ba12c9197b48f91bfc6918f4`、`b5b2e9c0644fe584f9a43a74d9f20012f5dc05cbb9c2166cc956cdaea77fc24d`。WSL 分配约 7.71 GiB 内存，重型构建共用锁，编译并发和 CUDA 重型池均设为 1。每 0.25 秒检查可用内存、swap 和系统压力，保留 2 GiB 可用内存、允许的 swap 增量为 0。补齐 CUDA 生产应用和四个验证目标的构建最低可用 5,237,208 KiB（约 5.0 GiB），系统累计换入和换出始终为 0。实际命令、JUnit、解析解、守恒与重启对照保存在本机临时目录 `/tmp/arch-r1-v1.MB1F2JmC`。

### K1 CUDA 启动与重网格拓扑绑定（已完成）

初建工厂与重网格事务直接借用 Runtime 的 `std::span<const backend::BackendTopologyBinding>`。五项数据为块指针、含拓扑代次的句柄、存储代次、逻辑边界计划和可选的 Hydro 面视图。已删除 CUDA 的重复类型和两处生产向量复制，并迁移仍在编译的验证调用方。四类 EOS 继续由原工厂建立设备资源，单块入口保持原有行为。[启动入口](../../src/driver/stages/DriverStages.h#L572-L584) · [批工厂](../../src/cuda/runtime/CudaBackendFactory.cpp) · [设备存储事务](../../src/cuda/runtime/control/CudaBackendStore.cpp)

设备只在构造或准备事务期间读取借用的绑定。槽位保存自己的面视图，设备存储保有句柄与代次，异步上传使用原有的流与资源所有者。重网格先激活候选树，再取得各子块的物理面。发布前失败时先清理候选设备存储再撤回 Host 拓扑；成功发布时先登记旧资源的退休事件，再由原有非抛出操作切换 Host 句柄、存储及驻留账本。[面视图与分配](../../src/cuda/runtime/control/CudaBackendResources.cpp#L326-L358) · [设备发布](../../src/cuda/runtime/control/CudaBackendStore.cpp#L256-L301) · [Host 发布与回滚](../../src/driver/runtime/DriverRegrid.cpp#L292-L333)

**编译边界**　修改前，根 CUDA 的 330 个项目编译单元有 144 个具备有效的 Ninja 依赖记录。其中 16 个对象读取 `CudaBackend.h`，全部已读取中立类型所在的 `ComputeBackend.h`，仅 1 个由 NVCC 编译。本轮沿用该类型的所有者。按真实 CPU/CUDA 构建的 Host 编译选项分别独立包含 CUDA 头，核对四个 EOS 批工厂和一个存储事务的 C++ 符号，均采用同一中立绑定。当前安装仅发布应用及运行数据。历史 CFL 源码快照的字节与 REL1 登记一致，仍对应当时的源码版本。

**实测验收**　以 R1–V1 签收的 CPU 和 CUDA 程序作改动前基线。设备侧先运行存储生命周期和重网格事务 2 项作为对照，修改后在 RTX 3060 Ti 上运行下列验证。

| 检查 | 结果 |
| --- | --- |
| 代次、回滚、发布 | CPU 的拓扑事务、后端接口和设备块存储状态机 3 项通过。CUDA 的存储生命周期、重网格事务、AMR 交换以及多块 Hydro、扩散和燃烧 6 项通过。均零跳过。4 和 41 组分的迁移分别注入失败再重试；旧代次在回滚后仍能读回原值，候选代次在发布前仅对事务可见，发布后拒绝旧访问，旧资源按事件退休。容量不足也能回滚。 |
| 正常启动与动态重网格 | 单块与三块 Sod 在相同非零边界速度下区分反射／流出；Sedov 在第 1 步生成贴壁子块并继续推进两步，CUDA trace 的拓扑代次由 1 到 2。每个后端在五个场景共生成 16 份 checkpoint，对同一后端的改动前后结果比较，32 对文件的 1,568 个数据集或属性逐项一致；候选 CPU/CUDA 的 16 对文件通过零容差校验，五份 CUDA 执行轨迹与各自基线字节相同。 |
| 原生二维柱坐标的新子块 | 同一 Gaussian 初态分别使用径向反射与流出边界，第一步从 4 个根块细化为 16 个子叶。第 3 步贴壁子叶首个活动单元的径向动量在两种边界下相差 0.00735837633，CPU 与 CUDA 都复现该差值。8 对跨后端 checkpoint 最大绝对差均为 0，同一后端的 16 对前后结果各有 12 个状态及拓扑数据集逐元素一致。缺少面视图在真实 CUDA 构造入口遭拒；显式全开放视图通过。另运行现有曲面设备守恒夹具，12 组通过。 |

CPU 复用 B2 的 Release/KLU 构建，CUDA 复用根目录的 Release/SM86 构建。CPU 应用与定向测试共执行 7 条编译命令；CUDA 应用和直接测试共 22 条，其中仅 `CudaBackendBoundary.cu` 使用 NVCC。另为现有曲面设备夹具编译 4 个 C++ 对象。GCC 命令保留 `-fno-fast-math -fno-math-errno -ffp-contract=off`，NVCC 的 Host 标志相同，并保留 `--fmad=false --ftz=false --prec-div=true --prec-sqrt=true`。WSL 分配约 7.71 GiB，编译并发与 CUDA 重型池均为 1，护栏保留 2 GiB 可用内存。CUDA 应用及直接测试构建期间最低可用内存为 5,442,460 KiB（约 5.19 GiB），系统累计 swap 换入、换出均为 0。

候选 CPU ELF 的 SHA-256 为 `688aad88113ea1ba5c15bcdd740722116c951213c5484189108b652dca9d615d`，CUDA ELF 为 `5cc3240e6983beb3ed3c6e8c048654732f7a03c7d65289269793fdab4470d566`。实际构建命令、JUnit、边界输入、逐项比较和设备 trace 位于本机临时目录 `/tmp/arch-k1.El58UDoW`，头依赖及五个 C++ 符号的前后对照位于 `/tmp/arch-k1-deps.bHT64uX8`。

DeepSeek 结合绑定的实际寿命、槽位自持的面视图及迁移完成标志，复核了直接借用、回滚与发布的边界。Gemini 4 Carbon High 独立复读了 K1 验收摘要。本机对照源码、设备轨迹和 JUnit 核实了两份意见。架构审计通过，文档检查覆盖 272 篇现行页面与 2,628 个本地目标，本计划的 166 个本地链接另已逐项核对。

### T1–D1 实施与验收（2026-12-03，JST）

本轮从 `/home/shiroakane/ARCH` 的 `main@2e05e66e3` 接续 K1 的未提交候选。工作树保留改动供审查。CPU 使用本机 Release/KLU 增量树，托管任务另外设置的 `-march=native` 未用于这次本机构建。下列实跑和工作流脚本检查均在本机完成。

| 任务 | 已验证的行为 |
| --- | --- |
| T1 范围与报告 | Native 与 Studio 共享 Git 取差异及路径校验，各自决定功能适用性。真实提交覆盖跨目录改名的旧、新两端、删除、未知扩展、混合修改、控制字符、非法 UTF-8 和缺失提交。无法判定时两端均须运行。用真实 Node 24 TAP 及 CTest JUnit 区分完整失败与截断或缺项。架构规则的同义负例按诊断归组，真实源码树交给 CI 的显式审计入口。新开发文档按目录职责自动参与链接检查。 [范围与报告](../../tools/check_ci_results.py) · [架构断言](../../tests/tooling/architecture/test_audit_architecture.py) · [文档选择](../../tools/check_documentation.py) |
| T2 原生测试 | 浮点分类和数组逐位填充分别在同一 Host、同一 CUDA 可执行文件中按参数运行。补偿求和保留独立编译目标。按名称核对全部 CTest 属性，CPU/KLU 74 项、CUDA 139 项在归并前后相同。Host、真实 RTX 3060 Ti 各 3 项在前后均通过。合并目标的实际 GCC 命令保留 `-fno-fast-math -ffp-contract=off`，NVCC 保留 `--fmad=false --ftz=false --prec-div=true --prec-sqrt=true`。隐藏 GPU 后设备两模式均返回 77，两端错误模式均返回 2。 [Host 注册](../../cmake/tests/HostTests.cmake) · [设备注册](../../cmake/tests/CudaTests.cmake) |
| S1 Studio | 旧 Make 构建在输入未变时再次执行前端编译。源码工作树拥有 `node_modules` 与 `dist`，CMake 在共享锁内核对依赖、输入和输出身份，候选完整后再发布。Linux 的 Ninja、Unix Makefiles 及原生 Windows 的 Ninja 使用同一组增量、并发及失败恢复控制。Windows 用 Node 24.22.3、CMake 3.28.3、Ninja 和可控 npm 进程；端到端桌面证据按下文另计。 [资产构建](../../cmake/studio/EnsureAssets.cmake) · [增量测试](../../studio/tests/desktop-dependencies.test.ts) |
| C1 CI | 保留 Tooling、CPU Release/KLU、Studio and Host 三个作业与唯一的 `CI required`。actionlint 通过。对工作流原样提取的总门执行 64 种作业状态组合，只有三项均成功时放行。实际根树相对于 HEAD 的 9,255 条路径含删除及新夹具，用隔离 Git 索引形成临时提交供两个正式 CLI 比较。两端均为 `required=true`，返回集合逐项等于独立 Git 清单；UTF-8 排序、各路径以 NUL 结尾的 SHA-256 为 `0f491efc18c368e7adb9d6ad6177424c893db7f6b1e513617ed5e1246112fff7`。CPU 低密度矩阵 72/72，运行报告及最终 PASS 一致。 [工作流](../../.github/workflows/ci.yml) |
| D1 历史与文档 | 逐项核对 `v1.4.1` 的 Git 对象身份后退出 8,900 条旧 results 路径和 3 条 archive 路径。现行 Jeans 输入、Sedov 计时、动态三维回放、第一定律与 NSE 回放、设备内存分析及其测试迁至对应模块。8 对重复的科学模块指南合入两份验证正文。API 和 Studio 共用的 28 份夹具逐字节核验，保留可运行的 session 客户端。两份旧 Studio 视频实施记录退出当前树。根 README 中文和英文各从 244 行减为 108 行，直接给出 CPU 与首次 Sod 命令。依用户决定，MPI 独立计划仅删除旧发布计划链接，第 7 节仍记录迁入当日原始文件身份。 [验证正文](../../validation/README.zh-CN.md) · [共享夹具](../../tests/api/fixtures) · [首次运行](../../README.zh-CN.md#首次运行) |

**工作树与实跑。** 基线 10,436 个 Git 文件、640 个 JSON、272 篇 Markdown（206 个 README）。现有工作树按 Git 已跟踪及未忽略的新文件、且文件实际存在计 1,464 个文件、56 个 JSON、187 篇 Markdown（125 个 README），涵盖两份本地计划。新路径上的 27 个 JSON 都是原有字节的测试或 Jeans 输入。生成的 `validation/**/results/` 由 Git 忽略。文档中的 28 个不同的 v1.4.1 仓库目标均在本地标签中查到对象。

- Python Tooling 完整入口在最终源码上 674 项通过、零跳过；另行执行的 `tools/audit_architecture.py .` 扫描真实源码树，退出 0。三个直接调整的范围/报告、架构和文档测试文件从 159 个方法收敛到 145 个，独立的 58 个进程与分配生命周期用例从旧运行目录进入发现范围。Linux Node 24 全量 468 项通过，生产 TAP 检查器确认未跳过或 TODO；原生 Windows 的 Ninja 定向 TAP 1/1 通过。
- 保持 Jeans 输入 SHA-256 `815c6369f5a33c3bd549dc86c43b876f542f6af00c78a2978155962d8a9eb1fe`。CPU 完成 1D／2D／3D 的九次演化及九次由 `t=0.01` 开始的续算，终点均为 `t=0.02`。根 README 的 64 单元 Sod 输入在第 104 步到达 `t=0.15`，生成 4 个 Plotfile 与 2 个 checkpoint，修复事件为零。保留的 API session 示例在同一 CPU 程序收到 ready、进度和成功结果。
- CPU 应用 SHA-256 为 `f0cd0e387860b44b1fca1f650d567923bb8059eac95a06196e34c7d60cd59f23`。CUDA 应用沿用 K1 的 `5cc3240e6983beb3ed3c6e8c048654732f7a03c7d65289269793fdab4470d566`。WSL 重型工作串行，单编译任务，至少 2 GiB 可用内存，允许 swap 增长为零。第一次 Jeans、真实 npm 构建及 lint 分别因系统 swap 增长 268、512、256 KiB 被中止。三次中止均保留。Jeans、真实 npm 构建、lint 三次成功复测的起点及峰值均为 1,036 KiB，资源阈值沿用原设置。完整 CPU/KLU 增量构建 111 个动作、405 秒，最低可用 4.90 GiB，起点和峰值 swap 同为 1,036 KiB。73 项非 Tooling 的 CTest 全部实际通过，耗时 198.5 秒。JUnit 完整性校验与 CTest 均返回 0。
- 第一定律与 NSE 回放分别解析 3、16 个案例并计算当前输入身份，在首次原生求解调用处截取输出参数，均指向临时目录。无旧 results 输入读取与源码树写入。设备内存分析的 58 个原有控制由支持 pidfd 的系统 Python 实跑。动态三维 Sedov 回放的负例通过，实际读取三维输入并派生第 1、5、10、20、40、41、80 步；以末观察点派生的 CPU 和 CUDA 输入分别通过真实 `--check-run`。两次均停在建网格与步进之前。
- 二维 Sedov 经正式矩阵入口运行 pilot。4×4、8×8 根块各运行 CPU/CUDA，4 次均到达 `t=0.02`，分别为 656、1,357 步，最终叶块 88、208，两对字段比较及动态 AMR 均通过。首轮运行期间一项 Python 测试文件发生变化，身份校验拒绝该次签收。冻结同一源码后完整重跑，前后源码、执行物与脚本身份一致，退出 0，435.6 秒内 swap 无增长。此次单次测量用于验收迁移后的入口；正式多轮性能计时和三维 80 步科学矩阵属于独立验证。
- Studio 在隔离源码副本用真实 npm 安装锁定的 305 个包，TypeScript、Vite 与 lint 通过。两个生成器的无改动重建均复用产物。改变锁文件后并发启动 Ninja 和 Make，实际只安装、编译各一次；分别引入 npm 安装错误和 TypeScript 错误，逐文件核对旧 bundle 得以保留，修正后恢复发布。WSLg 用锁定的 Electron 44.9.1 启动正式构建的桌面：首次缺少对应构建目录时打开项目选择页；以真实构建目录及配对执行物重试，Sod 项目页可见，关闭后 Host 退出。原生 Windows 本轮验收范围为增量构建及失败恢复。托管 Actions、完整 Windows 桌面流程与严格 cuDSS 属于各自的平台资格。
- 原始诊断按任务写在本机临时 `/tmp/arch-t1-d1.gTn5q98M` 与 `/tmp/arch-d1.thVo2LmQ`；仓库只维护本节及 [验证正文](../../validation/README.zh-CN.md)。

**独立复核。** DeepSeek 提出的跨目录改名、无效 Git 基线、失败与截断报告、跨构建树污染等检查已与实际 Git、TAP/JUnit、Ninja/Make 对照。Gemini 4 Carbon High 的官方 CLI 首轮返回了具体意见，指出应区分设备注册和实跑、回放输入和演化、Windows 构建和桌面，并列出每次内存复测的实测值。上述区分均已逐项核对。首轮返回格式超出网关限制，收尾超时；一次定点返修也超时。因此可追溯到 Carbon 首轮原始意见，未取得网关正式签收。最终工程验收依据本地原始收据。架构审计和 `git diff --check` 通过；文档检查为 187 页、2,005 个本地目标、零错误。

## 6. 已有验证与独立复查

以下实测对应 2026-12-02 的同一提交。

| 检查 | 结果与范围 |
| --- | --- |
| 文档、架构、Tooling | 基线 272 篇现行 Markdown、2,630 个本地目标，0 个链接/锚点错误。架构静态审计通过。Python Tooling 628 项通过，零跳过。 |
| CPU | WSL Ubuntu、CMake 3.28.3、GCC 12、Release、OpenMP/KLU 开启。注册 74 项，其中 73 项为非 Tooling 清单，覆盖锚点检查通过。实际构建并运行 9 项，几何度量、有限值分类、补偿求和、稀疏残差、Tabular 热力学、状态驻留、阶段调度、计划解析和后端契约均通过。 |
| GPU | WSL Ubuntu、NVCC 12.3/GCC 12、SM86、RTX 3060 Ti 8 GiB，KLU/cuDSS 关闭。注册 139 项，其中 138 项为非 Tooling 清单，`driver-cuda` 覆盖锚点检查通过。实际运行 5 项，包括有限值分类、固定数组填充、低密度可容许性、PPM 和补偿求和，JUnit 确认全部运行且通过。PPM 对 450 组离散模板做逐位 Host/Device 比对。 |
| Studio | 以基线隔离 checkout 运行，Node 24.21.0，锁文件安装，Sod H5 夹具按 LFS 指针核对。完整 Linux Node 套件首轮 463/464，两次定点复跑通过，完整复跑 464/464，无跳过或 TODO。lint 和带类型检查的构建通过。 |
| 本轮实测边界 | 完整 CPU/CUDA 应用矩阵、cuDSS、原生 Windows、Electron 窗口和远端 CI 本轮未执行。既有平台发布记录仅用于界定适用范围。 [v1.4.1 发布说明](../releases/V1.4.1.md) |

本机复核使用了临时配置和日志目录 `/tmp/arch-eng-audit.n3FBL9`，以及 Tooling 日志 `/tmp/arch-audit-tooling.A6LWrx.log`。CPU 与 CUDA 清单统计各自配置。可比较的几项定向 CTest 的 JUnit 记录为 `cpu-focused.xml` 和 `cuda-focused.xml`，Studio 两次完整记录为 `studio.tap` 和 `studio-repeat.tap`。

DeepSeek Flash 分别依据架构源码、CI 和测试源码摘录独立审查。Gemini 4 Neon High 使用同一基线的技术摘要独立复核缺项。Gemini 的首轮候选数字校验未通过，第二轮核对保留原文，采用独立审查意见。两种模型都指出结果目录和 API 示例需要追踪实际消费者，以及 GPU、Windows 或真实桌面证据的缺口。本机核对后按证据范围采纳。

以下假设经调用链核对后排除。GitHub 作业已使用带 `pipefail` 的显式 Bash，现有 `BlockHandle` 含 topology epoch，重网格按新 epoch 建立驻留记录并分配存储代次。完成事件在校验 `Complete` 状态后按操作值匹配。Tabular4D 通过 `tabular` 的表 rank 选择，内部 ID 无独立输入别名。当前 CUDA 实现提供引力执行器，引力场读入校验与执行内存侧匹配。可选操作的接口表达仍值得收窄。 [Workflow shell](../../.github/workflows/ci.yml#L19-L21) · [BlockHandle.h](../../src/amr/topology/BlockHandle.h#L30-L38) · [驻留转移](../../src/driver/runtime/StateResidency.h#L313-L330) · [重网格发布](../../src/driver/runtime/DriverRegrid.cpp#L280-L318) · [EOS 注册](../../src/driver/dispatch/PolicyDescriptor.h#L256-L276) · [引力执行器](../../src/cuda/runtime/gravity/CudaBackendGravity.cpp#L16-L34)

此前 Gemini 4 Carbon High 复核的构建串行边界、B2 的测试链接责任、返回 77 的设备资格、旧工作树本地指令和 D1/T1 交接，已并入第 2、4、5 节。

本次直接检查了 include、Ninja depfile、CLI/预检/Preview 正常入口、EOS 解析、后端构建与批接口。DeepSeek Flash 独立核对了 Host 与设备执行的差别、单块工厂的真实调用方和批量完成语义。Gemini 4 Carbon High 复读了本次冻结的架构决策与统一任务表。已采纳 B2/C++ 头的写入分界、V1 负例与 Host 职责、有效浮点标志改变后的基线，以及 D1 的活夹具与 C1 交接。随后本机逐字段对照并用 GCC 复核拓扑绑定，将 K1 从泛化的工厂审查收窄到启动与重网格的两处五字段复制。Carbon 的审阅材料为计划及局部证据；源码定位、编译见证与工作树交接均由本机核实。

## 7. A0 工作树交接记录

**2026-12-03（JST）已完成。** 在 WSL 的 `/home/shiroakane/ARCH` 和本次桌面会话的 `\\wsl.localhost\Ubuntu\home\shiroakane\ARCH` 都读到 `refs/heads/main`。实际从 `origin` 更新引用后，本地与远端同为 `2e05e66e3b09e3890488fb872cd842b1885f71e4`。旧根目录落后 86 个提交、没有独有提交；已跟踪文件干净，新增目标与根目录本地文件的路径冲突为零。

| 交接项 | 实际验证 |
| --- | --- |
| 分支与旧目录 | 在 `d7a6` 释放 `main`，在主目录用 `--no-overwrite-ignore` 接管并核对快进关系。桌面附件接口无法接入该 WSL 路径；核对原关联会话已结束该轮、旧目录无打开文件或运行进程后，使用 WSL 原生 `git worktree remove` 正常移除。其他九项工作树登记逐项一致。 |
| 计划与本地数据 | 工程计划、MPI 计划迁入同名相对路径，WSL 字节比较与 Windows SHA-256 一致。MPI 计划 SHA-256 为 `ea0d410ef308966939f0aa59cde95b4451c50a5bcc171327339c16941de92401`；工程计划迁入后在此写入交接记录。已逐文件保留旧目录独有的 4 份 MPI 本地材料及 26 份 Studio 集成运行文件，两份计划继续作为根目录的本地未跟踪文件。 |
| 日常维护入口 | 根目录 `AGENTS.md` 现指向本计划与日常根目录，项目 skill 采用包含原根目录全部正文及模块边界约定的版本。根目录原有编辑器设置、Studio 运行数据与构建目录继续使用各自位置。旧树的生成依赖、桌面构建包与缓存随 checkout 退役；两侧原指令及旧阶段计划可从 WSL 本地 `~/.local/state/arch-worktree-handoff/20261203-d7a6-local-guidance.tar.gz` 恢复。 |
| 资产与构建 | 两张重子 EOS 表、Helmholtz 表及 Sod H5 夹具均按当前 Git LFS 指针重算大小和 SHA-256。根目录重新生成 `build-cpu`，采用 CPU Release、GCC 12、KLU 与 OpenMP；CMake 的源目录与缓存目录均指向日常工作树。已从这里实际构建并运行 `math_classification` 和 `resolved_execution_plan`，两项均通过。全项目文档检查与静态架构审计通过。 |

工作树交接完成后的 A1 基线与扩展演练已写入第 5 节。

## 8. 交付前收尾复核（2026-12-03，JST）

本次以第 5 节的承诺逐项核对，代码与测试冻结在 Git 树 `3345e4a6133655516f6f6edd91d85117bf2b93d2`。随后修订文档，并在只含待交付文件的检出中验收。集群 SSH 实现留待本分支后续工作。

### 兼容层和实现层

- **CUDA 拓扑。** 启动与重网格直接传递同一种块绑定。CUDA 事务包装仍负责把后端中立的事务句柄绑定到具体设备资源，拒绝错误所有者、代次或未完成的上传。重网格先激活候选树以取得物理壁面视图，失败时先静止候选资源再回滚，成功时在发布前确认旧资源的退休 fence。单块工厂仍被设备测试调用，直接转交同一批工厂；`finish_eos_upload` 只有一次转发，将来整理该文件时可就地调用 `checked_quiesce`，保留同步及其错误传播。[设备事务](../../src/cuda/runtime/control/CudaBackendStore.cpp) · [重网格顺序](../../src/driver/runtime/DriverRegrid.cpp) · [工厂和 EOS 上传](../../src/cuda/runtime/CudaBackendFactory.cpp)
- **策略和生命周期。** RKL 在 Host 将已选方法映射为阶段参数，CUDA 另将实参与冻结的启动计划比对。EOS 的名称和表秩映射已有单一所有者，预检另外验证物理耦合。CLI 和 API 可共享边界身份值，各入口仍须保证回调在自己的作用域内有效。[RKL 方法](../../src/numerics/diffusion/DiffDispatch.h) · [设备阶段校验](../../src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp) · [EOS 规则](../../src/driver/dispatch/PolicyDescriptor.h) · [演化预检](../../src/driver/dispatch/ExecutionPreflight.cpp)
- **Studio 有一处可收窄。** Renderer 的 `RealInitPreviewProvider.start` 从两个旧 profile ID 推断模型，唯一产品调用点已经显式传入 Core 返回的模型。后续触及该入口时，可将模型身份改为必填，继续在 Host 兼容已公开的 profile ID，并保留缺失身份、过期请求和返回模型不符的拒绝测试。[调用点](../../studio/src/components/RealInitWorkspace.tsx#L168) · [Renderer](../../studio/src/data/RealInitPreviewProvider.ts#L24) · [Host profile](../../studio/host/previewProfile.ts) · [身份负例](../../studio/tests/preview-volume.test.ts)

### 测试和历史清理的实际消费者

四个旧浮点测试可执行目标在现行 CMake、CI、Studio 和验证脚本中均无调用。CPU 和 CUDA 仍分别注册有限值分类与固定数组填充，补偿求和独立编译。28 个 API 夹具能逐个匹配到旧示例的 Git 对象；CTest 与 Studio 在新位置读取它们。对 8,900 个 results 和 3 个 archive 退役路径另查了动态拼接入口，包括 Jeans 输入、二维 Sedov 计时、三维回放、第一定律和 NSE。27 份科学参数文件里的旧 README 路径属于来源注释，保留原字节。[Host 测试注册](../../cmake/tests/HostTests.cmake) · [CUDA 测试注册](../../cmake/tests/CudaTests.cmake) · [Studio 夹具读取](../../studio/tests/host-configuration.test.ts) · [后端矩阵](../../validation/backend/verify_runtime_matrix.py) · [微物理回放](../../validation/backend/run_microphysics_validation.py)

修正了普通链接检查无法识别的两类说明。所有权表曾把 v1.4.1 的稀疏 sanitizer 汇总脚本列为现行入口。现行稀疏轨迹由 `parse_transcript` 核对区间、覆盖及误差预算；当年的 racecheck 专用区间和逐路汇总已注明版本，当前后端 sanitizer 矩阵覆盖自己的 CUDA 用例。两份 EOS 指南也将表文件的字节数和 SHA-256 指回所选版本的 Git LFS 指针，并改用当前验证章节名。[所有权](ImplementationOwnership.md) · [验证正文](../../validation/README.zh-CN.md#燃烧与反应网络) · [EOS 指南](../../EOS_toolkit/README.zh-CN.md)

### Carbon 回执与验收

前次 T1–D1 首轮在 351 秒生成正文。三条备注长 342、775、816 字符，超过每项 300 的上限，待确认项也有五条，超出四项上限。官方 CLI 拒绝该结构并发起修正，400 秒时限内未产生正式结果。第二轮已初始化并接收输入，395 秒内没有完成事件，原生日志未给出进一步原因。两次记录均保留原状态。

本次将冻结的调用点、代码摘录、计划约束和迁移路径交给 Gemini 4 Carbon High，缩短回执正文并把单次时限设为 900 秒。官方 CLI 在约 423 秒返回结构化成功结果，网关保存正式候选；经源码和运行证据核对，以独立审查意见签收（作业 `80c589bf82534854a9af313c2cdcc9fc`，`ACCEPT / evidence_only`）。Carbon 指出 Studio 的旧 profile 反推和 EOS 收尾转发可收窄，事务校验、发布栅栏、预览身份拒绝与独立测试名仍有消费者。它另指出稀疏 racecheck 的覆盖边界：当前后端矩阵只对四个设备夹具做 memcheck/racecheck，不能据此签收 audit31。三维 Sedov 沿用第 5 节的预检证据。Carbon 审阅了冻结摘录，完整工作树的路径追踪和实跑由本机核实。

本机复测采用已有 CPU/KLU 和 CUDA/SM86 构建；本轮收尾只改文档，无需重新编译。两端的有限值分类、固定数组填充和补偿求和均实跑，JUnit 分别为 3/3、零跳过。CUDA 首跑因系统 swap 增长 4,608 KiB 中止；沿用 2 GiB 可用内存和零 swap 增长护栏，复跑起点与峰值同为 69,628 KiB。以干净检出的夹具调用真实 CPU 程序，配置 API 的 24 项通过；Studio 配置与预览身份测试 8/8，生产 TAP 检查器确认无跳过。CI 范围及报告检查 20 项通过，从基线到候选树的真实 Git diff 有 9,255 条路径，Native 与 Studio 均判定需要运行。架构审计通过，文档检查覆盖 187 页、2,026 个本地目标，全部有效；29 个不同的 v1.4.1 链接目标均在标签中找到 Git 对象。
