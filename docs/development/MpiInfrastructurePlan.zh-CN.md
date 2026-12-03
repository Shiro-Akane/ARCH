# MPI 设施构建计划

状态：设计草案，供审核。初次调查：2026-10-21（JST）；Windows 原生设计补充：2026-10-23（UTC+8）。本轮完成源码与规则调查、外部语义核查和实施分工设计；应用源码尚未修改，MPI 科学资格尚未验证。

## 基线与设计目标

本次分析固定在 `/home/shiroakane/.codex/worktrees/d7a6/ARCH` 的 `main`：

- Commit：`fe8f1f708cec34e42fa436f8cd21cec9285407e1`。
- Tree：`02e46d8861407a75cb98c69b3dd295e976602015`。
- 调查入场时工作树干净；聊天所在 `9379/ARCH` 仍为旧的 detached `9aaa5addd`，不用于推断当前实现。
- 当前源码后端枚举为 `Cpu, Cuda, Auto`；`src`、`include`、`cmake`、测试和 Studio 的相关扫描未见 MPI 调用或 MPI 构建选项。现有资格仍以既定 Linux／WSL2、CPU 与已验收单 NVIDIA GPU 为边界。

原则是可维护性和可读性优先，保留可复用的数学与执行所有者。用户补充允许把更合理的底层设施替换纳入计划，交由审核。因此，可以直接调整阻碍分布式所有权的结构，不要求为旧内部接口叠加兼容层。原始测试结果保留身份；重构后的实现按实际影响重新验收。

已检查适用的全局规则、两个 worktree 的 `AGENTS.md` 与项目 skill，以及全局 `multimodel-engineering`、operations、网关 README 和当前 provider policy；设计依照 [ImplementationOwnership](ImplementationOwnership.md)、[注释规范](CommentAndDocumentationStyle.md)和[配置契约](ConfigurationContractPlan.zh-CN.md)。初次调查从 Linux／WSL 执行；2026-10-23 工具宿主为 Windows，仍通过 WSL 只读核对同一 `main`，不据此认定已支持 Windows 原生计算。本文是 MPI 专题设计，实施进度应在审核后接入当前推进入口。

## 源码分布与接入边界

数量为该 commit 下 Git 跟踪的目录项，包含目录 README 等，不能当作 C++ 翻译单元数量。

| 位置 | 项数 | 当前职责与 MPI 影响 |
| --- | ---: | --- |
| `src/main.cpp` | 1 | CLI、API 分支、启动与异常边界；模拟启动时建立进程环境，API 请求继续走自身入口 |
| `src/core` | 34 | 配置、问题注册、浮点辅助、身份和平台设施；适合容纳很小的进程通信 owner |
| `src/driver` | 35 | 一个 Driver／Runtime、stage scheduler、三槽 residency、CFL、输出时序；扩展全 rank 一致的执行边界 |
| `src/amr` | 30 | 拓扑、局部存储、exchange plan、transfer、reflux；承担所有权划分及跨 rank 路由 |
| `src/cuda` | 118 | 设备存储、kernel、stream 和 CUDA 库适配；供应打包、拷贝和完成事件 |
| `src/numerics` | 73 | 重构、通量、积分、RKL、椭圆与 MG 数学；继续作为共享权威实现 |
| `src/physics` | 105 | EOS、网络、边界、引力等物理；MPI 不复制方程，引力需要完整分布式设计 |
| `src/io` | 16 | 共享 HDF5 序列化及 CHK／Plot；增加分布式文件集合的发布和读入策略 |
| `src/api` | 124 | 检查、preview、session 与资源限制；当前 Linux 限制独立于 MPI |
| `src/data`、`grid`、`interface` | 7／4／4 | 状态、几何及问题接口；只在真实分布式消费者需要时收窄或扩展 |
| `cmake`、`tests`、`validation`、`studio` | — | 沿现有构建、测试、科学验证和 GUI 入口扩展，避免新增第二套 runner／验证体系 |

关键源码锚点：

- [BlockHandle.h](../../src/amr/topology/BlockHandle.h)：UID 与 epoch 已区别于 pool index，但 UID 计数器和 epoch authority 当前是进程内对象。
- [AmrTree.h](../../src/amr/topology/AmrTree.h)、[MemoryPool.h](../../src/amr/storage/MemoryPool.h)：初始化遍历全域根块；pool 按容量预分配各块三份流体状态。启动多个相同进程会复制整域，并不形成空间分解。
- [ExchangePlan.h](../../src/amr/exchange/ExchangePlan.h)：端点已有逻辑位置、handle、phase 与 ordinal；可复用逻辑配方，但没有 rank／peer／MPI request。
- [DriverBoundary.cpp](../../src/driver/runtime/DriverBoundary.cpp)、[StageScheduler.h](../../src/driver/schedule/StageScheduler.h)：边界、同层、粗细层、corner／coordinate seam 与状态完成顺序已有 owner。跨 rank 执行必须服从这一顺序。
- [DriverRuntime.h](../../src/driver/runtime/DriverRuntime.h)、[StateResidency.h](../../src/driver/runtime/StateResidency.h)：继续持有当前状态、三槽、版本和生命周期，通信不能另外发布一份“当前状态”。
- [DriverMacroStep.h](../../src/driver/stages/DriverMacroStep.h)：尽管函数名含 `attempts`，当前实际只有一次 proposal、一次 `sync_dt` 和一次执行；不存在可直接沿用的自动重试循环。
- [ReductionSpec.h](../../src/driver/schedule/ReductionSpec.h)：Min／Max 有逻辑键 tie、NaN 和空集规则；守恒 Sum 要求按逻辑键顺序执行 binary64 `+=`，并拒绝合并 Sum partial state。
- [CompensatedSum.h](../../src/core/CompensatedSum.h)、[CompositeExecution.h](../../src/numerics/multigrid/CompositeExecution.h)：另有补偿求和；扩散诊断还有 `long double`。不能用一种 MPI 归约替换所有这些算法。
- [Dependencies.cmake](../../cmake/dependencies/Dependencies.cmake)：已有 OpenMP 开关，当前 HDF5 为 CXX／HL 串行调用；MPI 计算不要求先换成 parallel HDF5。
- [ArchPortability.h](../../src/core/ArchPortability.h)、[ResolvedExecutionPlan.h](../../src/driver/dispatch/capability/ResolvedExecutionPlan.h)：当前 GPU 注解和后端路由以 CUDA 为主，GPU 通信接口中立不等于已经有 HIP 计算后端。

## 建议的最小结构

MPI 表示跨进程分布，CPU／CUDA／未来 HIP 表示进程内计算；二者是独立维度。继续使用一个 Driver 和一个 Runtime，不新增 `MpiBackend`、`CudaMpiBackend` 等组合后端。

建议按职责扩展以下位置；名称为候选，实施前按实际调用关系定稿：

| 职责 | 建议位置 | 边界 |
| --- | --- | --- |
| 进程环境、communicator、rank／size、请求生命周期、消息收发 | `src/core/parallel/`，小型独立 target | `mpi.h` 只进入实现与专用测试；不持有 AMR 树、EOS 或数值算法 |
| 拓扑目录与 owner，逻辑 exchange 向本地／远端操作的映射 | 现有 `src/amr/topology`、`exchange` | 同一份逻辑拓扑权威；远端描述只含身份／位置／owner，不伪造可解引用 Block |
| 全 rank stage 顺序、失败一致性与提交点 | 现有 `src/driver/runtime`、`schedule` | 扩展现有 Runtime，复用 stage、ledger、slot 和 physical boundary owner |
| GPU 打包、设备／Host 传输及事件 | 现有 backend 执行适配处 | MPI 核心消费就绪的缓冲区；不识别具体 CUDA／HIP stream 类型 |
| 分布式输出集合、manifest、重分区读入 | 现有 `src/io/chk`、`plot` 与 Driver IO | 复用字段序列化与物理身份，不引入另一种科学状态 |
| 构建与测试登记 | 现有 `cmake/project`、`dependencies`、`tests` | MPI 可选依赖，target 局部链接，保持严格浮点与已有编译池 |

```mermaid
flowchart TD
    D[现有 Driver / DriverRuntime] --> A[AMR 拓扑、owner 与逻辑 exchange plan]
    D --> S[现有 stage / residency / IO 时序]
    A --> L[本地操作]
    A --> R[远端缓冲与收发]
    R --> M[小型 MPI 进程通信 owner]
    L --> B[CPU / CUDA / 未来 HIP 执行适配]
    R --> B
    B --> N[既有共享数学]
```

首版只需要明确的进程上下文、owner 映射和一批有生命周期的收发。避免为尚未存在的通信后端建设插件系统、任意 transport 注册表或深层继承。串行执行使用 size=1 的直接路径，数学循环继续由现有 owner 执行。

## 值得审核的底层调整

| 调整 | 原因与建议 | 对既有测试的影响 |
| --- | --- | --- |
| 拓扑元数据与本地流体存储解耦 | 当前 tree／pool 绑定了“所有叶块都在本进程”。直接让拓扑描述与 local handle→slot 映射各司其职；保留同一拓扑 authority，避免另维护第二棵物理树 | 部分结构／pool 断言需更新；逻辑邻居、几何、transfer 与守恒对照继续有效并重跑受影响集成 |
| pool 容量按本 rank 实际 owner 和明确的 AMR 预留分配 | 不把原全域 `MaxBlocks` 在每个 rank 各预分配一次；明确定义全域容量与本地预算，不暗改配置含义 | 新增全 rank 总容量、空 rank、局部耗尽与峰值内存检查 |
| boundary 接口区分本地访问与远端 payload | 当前执行器能够直接访问一组本地 Block；远端端点不能继续假装成本地地址 | 更新直接依赖旧存储形状的测试；保留原 logical plan、ghost／corner 和 admissibility oracle |
| 增加分布式 IO 集合层 | 单文件序列化并不负责多文件全局发布；新集合复用现有 shard 内容和序列化校验 | 串行格式回归保留；新增 manifest 完整性与不同 rank 数重启 |
| 将必需的设备内存／完成操作从 CUDA 专属调用中抽出 | 应基于实际 MPI pack／copy 消费者收窄接口；HIP 实施时再扩展注解、位运算与库适配 | CUDA 原图需重验受影响生命周期；不重写未变的数学参考 |
| Apple 所需 OS 设施替换 | 对 entropy、运行中 executable 身份及进程资源限制提供明确的 OS 实现；与 MPI 核心解耦 | 新平台证据新增，Linux 证据保持原身份；Studio／preview 单独验证 |

这些调整可以进入实施计划；不能用“保住旧内部测试”阻止合理结构变化，也不能把删除失败测试或放宽数值门槛当作重构通过。若测试约束的是已经退役的内部形状，应说明失效原因并替换对应断言。

## MPI 与 OpenMP 的执行契约

1. 建议 `ARCH_ENABLE_MPI=OFF` 为默认。启用时使用 MPI C API，从 C++ 调用，通过 `find_package(MPI ... COMPONENTS CXX)` 和 `MPI::MPI_CXX` 局部链接；不使用已移除的 MPI-2 C++ bindings。首版所需功能以 MPI-3.1 范围为目标，不因有 MPI-4／5 文档就强迫升级集群。
2. 模拟入口请求 `MPI_THREAD_FUNNELED`，核对实际 `provided`。所有 MPI 调用由初始化 MPI 的同一线程、在 OpenMP parallel region 外执行。`omp single` 可落到任意线程，不能当作满足 FUNNELED 的证明。首版无需 `MPI_THREAD_MULTIPLE` 或通信后台线程。
3. OpenMP 继续负责本 rank 内已有计算循环；MPI 不改科学线程设定。启动参数显式记录每节点 rank 数、每 rank OMP 线程、CPU affinity 和可见 GPU，防止超配。MPI OFF／ON 与 OMP OFF／ON 四种构建关系分别检验。
4. 复用现有 API／preview 分支，Studio 的检查请求继续直接启动独立进程。MPI 模拟 session 的资源获取放在适当的模拟启动边界，保证输入错误、启动失败和正常结束均有明确的初始化／清理顺序。
5. 配置、网格、species／network 身份、活动物理和全局控制时钟须一致。可以 root 规范化后广播，或各 rank 读取后比较规范化身份；不把本地文件路径或 pool index 当作跨节点身份。
6. 程序可预期的失败须在约定的阶段边界形成全 rank 共识，避免一部分 rank 进入 collective、另一部分直接抛异常。通信中断或进程丢失先采用明确终止策略；`MPI_ERRORS_RETURN` 并不提供故障恢复保证。测试使用 launcher 超时发现死锁，首版不引入 ULFM。

线程支持语义见 [Open MPI MPI_Init_thread](https://docs.open-mpi.org/en/v5.0.x/man-openmpi/man3/MPI_Init_thread.3.html)；CMake 的 `CXX`／`MPICXX` 区别见 [FindMPI](https://cmake.org/cmake/help/v3.22/module/FindMPI.html)。

## 分区、通信和全局状态

### 所有权与消息身份

首版可复制有明确规模预算的拓扑／owner 元数据，流体 payload 只存本地 owner 与必需 ghost。先沿现有 logical／Morton 顺序做确定性连续分区；不首批引入图分区库或动态 cost model。

采用一个明确的全域 UID／epoch authority，例如初版由 coordinator 统一发放并广播。迁移保持 block 的稳定 UID；拓扑／owner 计划更新时统一失效旧 binding。`BlockHandle` 保持物理块身份，不把 rank 编码进 UID。现有 pool index、C++ 指针、`size_t`、带 padding 的对象内存不能直接当作可移植消息。

消息描述至少绑定协议、拓扑／分区 generation、slot、state version、stage、phase、operation 与字段布局。MPI tag 使用有界 lane，查询 `MPI_TAG_UB`；epoch 和 UID 在校验过的 payload／计划中传递，避免 tag 随时间耗尽。明确整数宽度、binary64 payload 和大消息分块；首版对同构运行环境给出资格，异构 ABI／字节序不能靠裸 `MPI_BYTE` 声称支持。

### Halo、粗细层和重网格

先按既有配方划分本地与远端操作，再执行相同层次、X／Y／Z phase、粗细层与 corner／seam 完成顺序。分区边界属于内部邻接；物理边界仍由现有 BC owner 判断。不能对 rank 边缘套用 reflecting／outflow。

非阻塞首版可采用清楚的 `Irecv → pack → Isend → 本地工作 → Wait → unpack`；没有必要承诺通信计算重叠。前一依赖阶段的远端接收及 unpack 完成后，才能发布下一阶段可读的 ghost。缓冲区、字段视图、设备分配和 request 存活到实际完成；换槽、regrid、restart 或 finalize 前处理所有在途操作。

off-rank 粗细层 transfer 调用原 prolongation／restriction 数学。每个 reflux accumulator 有唯一 owner，贡献的方向、面积、stage 权重和求和顺序保持原定义，禁止双方各自施加一次修正。AMR 全家族 coarsen／refine、2:1 约束和 coordinate donor 均应在分区外可解析。

动态 regrid 采用全 rank prepare／validation、未发布的数据迁移、统一 commit。可验证的提交前失败维持旧已发布拓扑；不把本地 RAII 的回滚能力扩展成进程失联后的分布式恢复。coarse solve communicator 或空 rank 也必须遵守一致的 collective 时序。

### 归约与时钟

逐个登记现有消费者的求和类型、逻辑顺序、NaN／Inf、空集、tie 和精度，不能统一替换成普通 MPI 算子。

- Min／Max 合并保留逻辑键、accepted count 和状态。空 rank 先贡献未 finalize 的空 partial，global 结束才判全域空集。signed zero、NaN 和错误优先级按原 spec 处理；CFL 的正有效候选在完成这些处理后才可使用普通全局 min。
- `conservation_sum_spec` 的参考路径收集候选并按原 logical key 顺序回放；规模较大时使用有界分块合并／按全域顺序传递累加状态，不能先生成 rank-local sum 再加到一起。
- 补偿求和必须继续执行原补偿算法和输入顺序；`long double` 诊断独立登记。替换为另一种“更准确”的总和仍可能改变结果，需另外提交科学影响评估。
- 当前 ordered reducer 对重复／非严格升序键实际返回 `InvalidKeyOrder`。枚举中存在 `DuplicateLogicalKey` 不能作为当前返回行为的证据。
- 全 rank 使用同一 CFL／扩散／burn 建议与最终 `dt`、结束条件和输出时钟。当前 macro 只有一次调用；先设计成功后共同推进、失败共同终止，自动重试／全状态 rollback 不列为已有能力。

普通 MPI reduction 可改变浮点运算括号顺序；即便自定义 op 设置非交换，也仍要求结合性。因此不能靠 `commute=false` 获得 serial left-fold，见 [MPI Forum reduction 规范](https://www.mpi-forum.org/docs/mpi-4.1/mpi41-report/node134.htm)。严格顺序造成的成本应实测；若后续需要新的可重现求和算法，应另列定义、误差和测试影响供审核。

### 输出、重启与引力

建议生产分布式 checkpoint 采用每 rank 独立 shard，加全局 manifest：每个 shard 关闭并校验成功、所有参与者确认后才发布 manifest。空 rank 没有 payload 时在集合元数据中表达，不能触发当前 `write_chk` 的“空 hierarchy”错误后留住其他 rank。重启验证所有 shard／全域逻辑覆盖、时钟、布局和身份，再按新的 owner 分发，目标支持 2→3 等不同 rank 数。

复用原 HDF5 字段和科学身份校验，分布式布局元数据应明确版本化；不把新的 MPI build/source/profile 条件附加成原生 CHK 的新准入门。shard 是新集合协议的成员，不能冒充可独立重启的完整旧 CHK。若现有 reader／writer 将全域完整性校验与字段编码绑在一起，直接拆开该边界：成员校验本地 payload，集合 loader 校验全域覆盖，再交给现有拓扑／状态恢复 owner。现有小型串行 Plot／分析消费者继续可用；新增分布式集合的消费能力必须明确登记。root gather 仅用于有资源上限的小型参考／导出，不默认复制整域 payload 到 root。parallel HDF5／MPI-IO 待实际 IO profile 证明收益后再评估，届时另核 C API／依赖与文件集体调用契约。

自引力单列完整阶段：算子、密度和场 halo、restriction／prolongation、MG／FGMRES norm、周期零空间／密度均值、孤立边界质量矩、coarse solve 与场发布都必须覆盖。小型 coarse operator 可评估有界复制，不能每 rank 重做整域求解后宣称分布式引力。仅补一个全局 norm 不足以启用；尚未合格的 rank>1 物理组合在启动分配／输出前明确拒绝，既有串行组合保持其原支持边界。

## GPU MPI 与平台顺序

### GPU 通信必须具备两条明确路径

首条为可移植 Host staging：`device pack → 完成事件 → device→Host → 完成 → MPI → 接收完成 → Host→device → unpack 完成 → ghost 发布`。传输只覆盖必需表面／字段，复用有界缓冲；pinned Host 内存由设备 owner 提供优化，普通 Host 缓冲仍可作为正确性路径。

第二条为经过实机验证的 device-aware MPI：设备 pack 完成后传设备指针，request 完成后才能解包或复用。MPI 核心不包含 CUDA／HIP API。device-aware 表示 MPI 能接受设备缓冲，不等于已经证明 GPUDirect RDMA、零拷贝或 stream-aware；各操作、datatype、库版本和网络路径分别验证。首版优先连续打包的 point-to-point，标量控制归约仍走 Host。

可设计 `host / auto / device-required` 策略：auto 按参与链路的共同已验证能力选择并记录实际路径，device-required 不满足就共同拒绝。探针是版本和平台限定的适配：Open MPI 的 CUDA／ROCm extension、MPICH 的对应机制都不能直接进入通用数值头。能力不明确时先选择 Host 路径，避免用一次潜在崩溃的设备指针发送“探测”后继续运行。

每节点默认一 rank 一 GPU；通过 shared-memory communicator 得到节点局部信息，尊重调度器设备可见性。只有一张卡可见时 ordinal 通常应为 0，不能直接使用 global rank 或盲目 `local_rank % device_count`。检查同节点实际设备分配，明确多 rank 共享一 GPU 的诊断范围；本机一张卡不能证明多 GPU 或跨节点通信合格。

Open MPI 已有 [ROCm-aware MPI](https://docs.open-mpi.org/en/v5.0.x/tuning-apps/networking/rocm.html)，该版本正式 ROCm transport 为具备 ROCm 支持的 UCX；[CUDA 文档](https://docs.open-mpi.org/en/v5.0.x/tuning-apps/networking/cuda.html)也列明操作支持差异。MPICH 的 [GPU 支持说明](https://github.com/pmodels/mpich/blob/main/README.md#3-gpu-support)覆盖 CUDA、HIP 和 Intel Level Zero；这些是通信生态证据，尚不构成 ARCH 对这些设备的计算资格。

### AMD 与 Apple 的推荐先后

| 目标 | 推荐时机 | 原因与资格边界 |
| --- | --- | --- |
| Linux AMD CPU | MPI 基础阶段 | 与 x86 CPU MPI 同一条路线；按实际编译器与硬件重验，无 GPU 依赖 |
| AMD GPU 可移植性小样 | MPI 主接口冻结前 | 检查 HIP 编译、注解／intrinsic、wavefront 假设、buffer／event 与库依赖，及早防止接口锁死 CUDA；本轮只作源码评估 |
| 完整 HIP 单 GPU 后端 | CPU MPI 与缓冲／完成契约稳定后，或有硬件时独立推进 | 先证明计算正确，再在同一 MPI 路线加入 Host staging；无需等待全部分布式引力，也不阻塞 CPU MPI |
| HIP MPI 的设备直传 | HIP 单卡与 Host staging 通过后 | 独立验证 ROCm-aware 栈和真实设备／网络；不从 CUDA 的结果继承资格 |
| Apple Silicon CPU 单机／OpenMP | 可在 MPI 前或与其基础阶段并行，独立小任务 | Apple 单机计算有直接价值，不应以完成 MPI 为前置；先解决 OS／build 的明确障碍 |
| Apple CPU MPI | CPU 移植可运行后做低优先级兼容测试 | 适合开发、教学、算法验证或多台 Mac 的受控任务；默认单机继续串行／OMP，不强制安装 MPI |
| Apple GPU／Metal | 后置的独立可行性项目 | MSL 4.1 无 `double`／`long double`，不能直接承接当前双精度共享数学；统一内存不等于具备可交给 MPI 的已验证设备缓冲语义 |

HIP 不能靠新增一个编译开关获得：当前 `ArchPortability.h` 使用 `__CUDACC__`；部分共享代码存在 CUDA device intrinsic；路由、编译源清单及可选 cuDSS 也需逐项审查。共享数学应保留，执行／内存和确有必要的库适配可直接改进现有结构。HIPIFY 只提供候选迁移，仍需检查不支持 API 与库及实机数值结果，见 [AMD porting guide](https://rocm.docs.amd.com/projects/HIP/en/docs-7.1.0/how-to/hip_porting_guide.html)。无需为了 MPI 全仓迁移到 Kokkos／SYCL 或引入另一套 GPU 框架。

Apple CPU 的具体障碍已在源码找到：`RunIdentity.h` 非 Linux 分支直接拒绝；`FileFingerprint.cpp` 非 Linux 的运行中 binary 摘要为空；preview／session 资源限制目前为 Linux 专属。还应核对硬编码 `-march=native`、IPO／linker、libomp、HDF5／KLU、`long double` ABI 和核数据精度往返。macOS CPU 资格、Studio 资格、MPI 资格分别建立。

MPI 本身适合保留 Apple CPU 可选兼容：Open MPI 的[当前开发分支平台说明](https://docs.open-mpi.org/en/main/release-notes/platform.html)列出 Apple Silicon/macOS CI；这是生态可行性，不能代替选定稳定版本和 ARCH 的实机测试。Apple GPU 的限制来自直接读取的 [Metal Shading Language Specification 4.1 §2.1](https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf)；不能把字段降成 float 来保持表面上的“支持”。

推荐主顺序：CPU MPI 基础 → 固定网格闭环 → AMR／重启；GPU Host staging 在固定网格闭环后即可独立推进；HIP 后端随后接入，device-aware 优化更后。Apple CPU 独立并行；Apple GPU 后置。

## Windows 原生支持与编译设计

补充调查日期：2026-10-23（UTC+8）。本轮工具宿主为 Windows，真实源码仍位于 WSL 的同一冻结 main；本节只给出设计，没有修改 CMake、应用源码、Studio、测试或系统配置，也没有进行 Windows 构建。

### 仅更改编译器是否足够

**不足以使整套系统在 Windows 原生运行。** 编译选项和依赖选择可以解决部分构建问题，但无法改变源码中非 Linux 路径的显式拒绝，也无法提供 `/proc`、Linux 资源限制和进程身份语义。本计划中的“Windows 原生”指可由 Windows 直接执行的 PE／COFF 程序及原生依赖，运行时不依赖 WSL、Cygwin 或 MSYS POSIX 子系统；在 MSYS2 的 UCRT64／CLANG64 环境中构建原生程序仍可作为候选路线。

先划分四个可独立验收的目标：CPU CLI、Windows CUDA、原生 MPI、完整 Studio。CPU CLI 可先落地；后面三个目标不能由“已经生成 ARCH.exe”推定通过。

| 源码证据 | 仅换编译器的局限 | 应纳入审核的最小调整 |
| --- | --- | --- |
| `cmake/project/BuildOptions.cmake` 全局写入 `-O3 -march=native -DNDEBUG`；`Application.cmake` 按 compiler ID 配置严格浮点；链接器探针候选使用 GNU 风格参数 | MSVC 参数体系不同；Clang 名称也不能说明它使用 GNU 还是 MSVC frontend／ABI；优化与链接成功不等于保留严格浮点 | 在现有 `arch_build_contract` 和 build options 中按 compiler frontend、平台、语言及配置选择选项；保留 C／C++／CUDA Host 一致性、IPO 真链接探针和编译池 |
| `src/core/files/RunIdentity.h` 非 Linux 分支直接抛异常 | GNU／MinGW 的编译模式也不会把 Windows 变成 `__linux__` | 为现有身份函数提供 Windows OS entropy 实现，例如评估 `BCryptGenRandom`；保留 UUID／失败语义，避免 PID／时间随机替代 |
| `src/core/files/FileFingerprint.cpp` 非 Linux 的 running executable 摘要为空 | 替换编译器不会补足运行中映像身份 | 在既有 file owner 内设计 Windows 映像路径／文件 handle 身份与摘要获取，检查路径替换和 Unicode；不新增原生 CHK 的 build/source/profile 门 |
| `src/io/hdf5/HDF5Writer.cpp` 直接使用 `<unistd.h>`、`mkstemp`、`close`，并在同目录发布临时文件 | 一些 CRT 可能提供部分兼容函数，但不能据此认定完整发布语义等价 | 复用现有 writer，替换平台专属的安全临时文件与替换操作；验证独占创建、覆盖、打开 handle 冲突、中断清理及旧目标保留。当前原子可见性不承诺断电持久化，不能在移植中夸大 |
| `src/api/resources/WorkerLimits.cpp` 非 Linux preview/session 直接拒绝；`tools/run_memory_guarded.py` 使用 `/proc`、pidfd、`prctl` | 编译成功仍不能运行完整受限 preview 或复用原护栏 | 单列 Windows 进程资源／生命周期方案，评估 Job Objects、受控进程 handle 和子进程回收，保留 CPU／内存限额及进程身份保证 |
| `studio/host/atomicConfig.ts` 明确拒绝非 Linux 写入；`runWorker`／`runSupervisor`／`source`／Plot 读取使用 `/proc`、目录 FD 或进程组 | Electron 窗口可打开不等于 Configure／Run／Restart／Inspector 全链路可用 | 在现有文件／监督 owner 内提供 Windows 实现，保留项目根边界、替换竞争、取消、断线恢复和进程树归属；不用禁用这些检查来取得“兼容” |
| `DriverRuntime`／`DriverIO` 的扩散诊断使用 `long double`；`HelmEos.h` 的表格坐标构造也使用该类型；验证工具检查原生 long-double 十进制往返 | MSVC 的 `long double` 与 `double` 表示相同，不能继承 Linux 现有精度与往返资格；影响不只是一项编译警告 | 逐个追踪真实消费者、常量／中间值和序列化；明确目标 ABI 的 `digits`／`max_digits10`。若需改变精度实现，应提出单独数值设计，保留原门槛并重验受影响消费者 |

这些问题适合直接修正现有职责边界。优先为已有文件身份、文件发布、进程限制函数补平台实现；不新增一个囊括所有算法／资源的泛化 Platform 对象，也不为迁就旧内部形状再套兼容层。

### 编译器和依赖候选

建议先进行两个有界的工具链可行性检查，然后根据精度、依赖闭包、CUDA 目标和维护成本选择正式发行链，不长期维护全部排列。

| 候选 | 有利条件 | 必须解决的问题 | 建议定位 |
| --- | --- | --- | --- |
| x86-64 MinGW-w64 GCC＋UCRT64 | 与当前 GNU 编译选项和 CPU 生态接近；可生成 Windows 原生程序 | 验证目标 `long double`、数学库与格式化往返，而不是假定等同 Linux；HDF5／KLU／OpenMP 等需相容构建；不能混入 MSVC C++ 对象或 LTO；运行包检查无 MSYS／Cygwin DLL 依赖 | 优先评估的 CPU 原生小样；不据此承诺 Windows NVCC 路线 |
| MSVC，或明确使用 MSVC ABI 的 clang-cl | 与 Windows 原生 SDK、库打包及 CUDA 官方宿主生态更接近 | 参数与 frontend 分流、严格浮点、OpenMP runtime、CRT／Debug-Release 一致性；尤其需要解决或明确拒绝不满足的 long-double 精度契约 | 若 Windows CUDA／发行生态是优先目标，应重点评估；不是直接换 compiler executable 就完成 |

Clang 的 driver 名称与目标 ABI 应分别记录；“使用 LLVM”不能证明保留 GNU long-double 语义。MSVC 的 `/fp:strict` 可作为待验证候选，不能未经测试当作现有 GNU／NVCC 浮点 flags 的完整等价替换。验证必须覆盖 reassociation、隐式 FMA、显式 `std::fma`、NaN／Inf、subnormal、signed zero 和补偿求和；编译器把参数忽略或链接 CRT 改变行为都应被检出。

依赖沿现有 owner 管理：HDF5 CXX／HL、HighFive、KLU、OpenMP、可选 CUDA／cuDSS 按同一目标架构、CRT 与兼容 ABI 解析。管理器可评估现有系统包或 vcpkg 等来源，但不要把选包工具混同为科学资格。区分 `.dll`／import library、运行时搜索路径、安装后迁移与单／多配置生成器；共享数学、生成网络的源定义及已有 LFS 离线资产机制保持。运行包使用依赖清单核对，不能依赖开发机偶然存在的 PATH。

MSVC 的类型表示见 [Microsoft 浮点转换说明](https://learn.microsoft.com/en-us/cpp/c-language/conversions-from-floating-point-types?view=msvc-170)，浮点模式见 [Microsoft /fp](https://learn.microsoft.com/en-us/cpp/build/reference/fp-specify-floating-point-behavior?view=msvc-170)。MinGW／原生环境的区分见 [MSYS2 environments](https://www.msys2.org/docs/environments/)，Clang 与 Microsoft ABI 的关系见 [LLVM MSVC compatibility](https://clang.llvm.org/docs/MSVCCompatibility.html)。这些资料说明候选约束，不证明 ARCH 已可构建。

### 与 GPU 和 MPI 的关系

Windows CUDA 应按选定 toolkit 的官方 host-compiler 表单独配置和验收。当前公开 [NVIDIA Windows 指南](https://docs.nvidia.com/cuda/cuda-installation-guide-microsoft-windows/index.html)列出 MSVC／Visual Studio 支持组合；不能把 Linux GCC／NVCC 图、MinGW CPU 成功或 clang-cl 一般兼容性，扩大成已受支持的 Windows CUDA 宿主组合。GPU 严格浮点、stream／分配、库依赖及科学门仍需实机检查。

Windows 原生 MPI provider 可以评估 [MS-MPI](https://learn.microsoft.com/en-us/message-passing-interface/microsoft-mpi) 和当前有 Windows 发行的 [Intel MPI](https://www.intel.com/content/www/us/en/developer/articles/release-notes/mpi-library/2021-18.html)。应按本计划真实使用的 C API、FUNNELED 线程级别、datatype／count、communicator 和 launcher 逐项探测，特别核对 `MPI_Comm_split_type`／`MPI_COMM_TYPE_SHARED` 等要求；不能因为存在 `msmpi.dll` 就宣称满足原 MPI-3.1 目标。provider 不满足时记录阻断，由审核决定替代 provider 或有据调整设计，不悄悄降级契约。历史 Open MPI Windows 二进制不能作为当前受维护部署方案。

Windows GPU MPI 的首个目标仍是 Host staging。Intel 当前 release notes 将 accelerator 支持限定为 Linux，不能将其 Windows CPU MPI 资格推导成 Windows CUDA／HIP device-aware 资格。AMD 的 Windows runtime、数值库覆盖及 MPI 设备通信也应逐项查询和验收，不继承 Linux ROCm 栈的结论。

### 推荐顺序和验收出口

| 阶段 | 拟定内容 | 实施后应满足的出口 |
| --- | --- | --- |
| W0 编译／精度设计 | 比较两个有界工具链小样的 frontend／ABI、严格浮点与依赖闭包；逐个记录当前 Linux 专属接口 | 给出正式工具链建议与必要源码适配清单；本轮只完成源码／文档调查，小样待执行 |
| W1 原生 CPU CLI | 审核后实施 build contract 和必需 OS 文件／身份适配，先 CPU／MPI OFF，按需要分别验证 OMP OFF／ON | 从 Windows 直接运行代表输入、Plot／CHK／fresh；字段与守恒按原门槛对照；安装迁移及本机 DLL 闭包明确 |
| W2 Windows CPU MPI | 在已可运行的 CPU CLI 与稳定 MPI 接口上接入合格 provider | 1／2／3 rank、空 rank、失败退出、分片集合和不同 rank 数重启；不依赖 WSL 的 launcher 或 ELF |
| W3 Windows CUDA | 使用正式支持的 host/toolkit 组合重验当前 CUDA 计算与资源路径 | 原单 GPU 功能、精度、IO／fresh 合格；GPU MPI staging 另验，多 GPU／device-aware 范围另记 |
| W4 完整 Studio | 文件身份／原子写入、worker 限额与进程监督、原生包及 DLL 解析 | 真实 Configure→Build→Preview→Run→Restart→Plot／Inspector，加取消／失败／关闭恢复；不是仅测试 Electron 渲染 |

W0 可与 Linux MPI 基础并行，W1 也无需等待分布式引力完成。Windows MPI 放在原生 CPU 和共用 MPI 契约之后，Windows GPU 与完整 Studio 各自推进。共享的文件／OS 改进可能同时帮助 Apple CPU，但各系统安全语义与数值资格分别验收。本轮只修改计划及调查记录，没有开始这些阶段的源码或构建工作。

## 实施阶段与出口

以下是拟定任务，均不表示已经实现或通过。阶段可形成多个小 PR；按实际接口与消费者划分，避免同一批同时改变拓扑、GPU 数学与序列化。

| 阶段 | 内容 | 依赖与出口 |
| --- | --- | --- |
| M0 基线／契约 | 固定 main／输入／适用证据，列全全局 reduction 与生命周期消费者；AMD／Apple 做最小可移植性调查 | 本轮完成源码设计部分；硬件／构建探针待执行；审核必要的底层调整 |
| M1 进程与构建 | 可选 MPI target、session、communicator、FUNNELED、错误协议、规范化配置身份；size=1 接入 | MPI OFF 原路径、MPI ON n=1 对照，OMP 两种构建、缺 MPI／线程级别不足等拒绝通过 |
| M2 固定网格 CPU 闭环 | owner／local pool、同层及 periodic halo、全局 CFL／控制、符合原定义的归约、最小 shard／manifest IO | MPI 理想气体 Cartesian hydro 1／2／3 rank 对照；不能把只启动多个进程计作空间分解；尚未支持的多 rank 物理明确拒绝 |
| M3 AMR | 先固定 mixed-level 的远端粗细层／reflux／seam，再动态 regrid、迁移与不同 rank 数重启 | 复用既有 transfer／几何 oracle；全家族跨 rank、旧 handle、提交前失败与守恒通过 |
| M4 GPU Host staging | 现有 CUDA backend 的表面打包、缓冲与事件接入；先固定网格，再覆盖 M3 路线 | 可在 M2 后推进；需要真实两 GPU／跨节点证据才能声明对应范围；单卡多 rank 只作有限诊断 |
| M5 HIP 计算与 MPI | 按已冻结的 buffer／完成职责实现 HIP；先单卡，再同一通信协议的 Host staging | 依赖真实 AMD 硬件与既定共享数学；可与 M3／引力独立，支持矩阵逐项记录 |
| M6 设备通信优化 | CUDA／HIP 各自的 device-aware 探针与连续 payload 传输；保留 Host 路径 | 对已合格 GPU 路线测端到端及 pack／wait 成本；同输入、资源和数值门槛下才评估收益 |
| M7 全物理与引力 | burn／RKL 的全局建议和 stage 顺序、分布式自引力全部必要算子／边界与 coarse solve | 可拆成独立物理包；只对被实际验证的模型／组合签收，不默认全排列合格 |
| M8 分发与支持矩阵 | CPU MPI CI、实机 GPU／网络记录、部署／启动／重启文档、必要 Studio 消费者 | 明确 serial、MPI CPU、GPU staging、device-aware、平台／模型各自已验范围；原始失败与旧基线保持 |

## 验收与已有测试证据

维持既有物理定义、严格浮点、O7、源项／守恒各自门槛。ENUC `5e-9`＋`5e-12` 与适用的 `1e-12` 等原标准不能因并行切分自动放宽。新平台与并行结果须说明源版本、编译器、MPI 库、设备、线程、分区、路径、输入与原终点；一次 smoke 不扩大为全科目资格。

| 层次 | 需要的检查 | 与既有证据的关系 |
| --- | --- | --- |
| 默认／单 rank | MPI OFF 原构建与受影响集成；MPI ON n=1，OMP OFF／ON；原 API／GUI 请求边界 | 冻结证据继续证明原实现，不能冒称为改后源码结果 |
| 分布式 owner／halo | 1D–3D、非整除分区、2／3 rank、无 payload rank、周期／物理边界、corner、species、消息分块及乱序完成 | 比较逻辑 key 对齐的状态与原 boundary oracle，检查 ghost 与 interior 不混算 |
| reduction／时钟 | cancellation、signed zero、NaN／Inf 按 spec、全域空集、跨 rank 重复键、不同分区和 OMP 线程 | 精确语义测试比较 bits／key／count／status；科学场仍按各自原门槛 |
| AMR／源项 | mixed-level、跨 rank reflux、coarsen 家族、连续两次 regrid、三槽／epoch、diffusion 和 burn 时序 | 复用原共享数学参考，重验改变后的执行／生命周期与守恒预算 |
| 输出／续算 | 缺 shard、写失败／中断、manifest 未发布、2→3 rank、序列化精度、全域覆盖与自身 fresh | 使用既有 restart／fresh 对照方法，新增集合协议测试 |
| GPU | Host staging 与 device-aware 对同 CPU／同设备基线；事件未完成／缓冲提前复用的负控制；真实多 GPU／多节点 | 原单卡 CUDA 结果不能证明 MPI、HIP 或 RDMA |
| 引力 | 周期均值／零空间、孤立质量矩、MG residual／coarse、势与力、能量／边界做功 | 延用原物理 identity 与 oracle；局部势拼接不能代替全域解 |
| 成本 | 同输入、相同步数／终点与线程预算的强／弱扩展、每 rank 及节点总 RAM、设备峰值、消息／IO／归约成本 | 不复用旧单机成本作为分布式提速；首轮先证明正确和有界资源 |

CI 复用现有 CMake／CTest、tooling、LFS 资产准备、资源护栏和科学 runner。PR 上使用有死锁检测的短 MPI 用例；长程与真实设备验收按原证据分层执行。新结构导致旧内部测试变化时，提交中逐项记录“仍适用／需重跑／断言失效并替换／尚缺实机”，不反写旧收据，也不以跳过代替通过。

## 分工与本轮状态

| 承担者 | 本轮与后续职责 | 写入与验收 |
| --- | --- | --- |
| 主智能体 | 冻结设计、平台资料、实际源码核对、必要结构取舍、集成与数值验收 | 本轮只写设计与调查记录；正式实施前固定每文件 writer |
| DPS 拓扑审查 | 已实际审查 UID／epoch、全域分配、exchange phase、local transaction | 已独立核对并采用为设计证据；未写项目或执行测试 |
| DPS 归约审查 | 已实际审查 reduction／FUNNELED／IO；一次合并定点返修纠正 manager 的 retry 描述 | 只采用核实部分；错误状态名、过宽 min／平台推断和改求和语义的建议未采用 |
| Gemini 文档 | 审阅冻结后的计划文字、术语、阶段依赖及 Windows 补充；后续不承担源码实现或数值裁定 | 2026-10-23 已打开官方窗口，用户报告生成请求被地区条件拒绝；公开代理出口显示日本，用户确认账户关联地区受支持。尚未取得 Gemini 审阅结果；已准备官方独立界面可用的审阅包，消费账户的网关接入另按当前服务规则评估 |
| 后续 DPS 实现者 | 可选进程／构建、owner／exchange、IO／测试分别在接口稳定后派发 | 各自隔离工作区、明确 allowed paths；共享 Runtime／拓扑提交决策由主智能体串行集成 |

网关 owner／goal 为 `arch-mpi-plan-20261021`。DPS 初轮 job：`91678e2c7eb64afbb865b7876ae0f63f`、`d4cf8eab9e51427591b53e6ffc7e259e`；归约返修：`b0fac4bcc1d14c59939fa903445c8d67`。既有任务、产物与独立审查存于原私有网关账本；2026-10-23 没有追加模型调用，原预算与累计用量不重置；项目调查收据保留基线、文件摘要、采用范围、实际检查与成本，避免把 provider 成功当作实施验收。

本机检测到 Open MPI `4.1.6`。普通沙箱下版本查询同时出现 socket 权限提示；本轮没有编译／运行 ARCH MPI 程序，也没有以该提示判定应用失败。AMD GPU、Apple、跨节点与真实多 GPU 均为待验证范围。

审核重点：是否采用上面的 topology／local storage 直接解耦；是否接受以 M2 作为第一个可验收闭环；是否采用 shard＋manifest 作为首个分布式持久格式；以及 Apple CPU 独立推进、Apple GPU 后置的优先级。审核通过后，先开展 M0 探针与 M1，不把本设计草案当作已实现能力。
