# GPU MPI 与 AMR 应用接入（2026-11-12）

2026-11-13 应用候选进度见本文末尾 A4：CPU/CUDA 的正式 MPI 根网格启动、
一维／二维 level 0..3 AMR、集合输出与同 rank 数重启已接入原 Driver。历史各节的
“尚未开放”描述对应当时提交；当前支持边界由末尾记录和 ExecutionPreflight
共同说明。分支为 MPI/gpu-amr-integration，GPU 增量尚未合并 main。

## 起点与范围

本阶段从已验收的 CPU Host MPI 提交 4aae33e4 开始，包含朋友 main 的
2e05e66e。双方仓库使用同名分支 MPI/gpu-amr-integration；上一阶段分支保留。
自有 main 已包含 CPU 阶段，后续 GPU 增量先在本分支验证。

用户已授权继续 GPU MPI 与完整 AMR 集成。这里的“完整”是后续验收目标，
不是当前能力声明。CPU 双 rank、二维 Cartesian、level 0/1/2 的迁移与重网格
结果见 [前阶段记录](MPI-NextSteps-20261101.zh-CN.md)；不能据此开放任意
MPI-AMR 或 GPU 应用。

## 实施次序与验收

| 步骤 | 落点与具体工作 | 开放条件 |
| --- | --- | --- |
| G1：GPU Host staging | 复用 ExchangePlan 和现有 CUDA gather/scatter；仅传交换切片；先验证 MPI 与设备完成顺序，再接入现有 GhostExchange / CudaBackend / residency | 字段、species、全部槽和角点与独立 oracle 对照；不分配远端设备块；失败不能发布有效 ghost；实际流量及峰值内存可核对 |
| G2：跨 rank mixed-level GPU | 复用 coarse/fine cell plan、通量注册与 reflux 配方；设备准备紧凑包，Host MPI 传输，原设备执行器消费 | 最小五叶跨 rank 案例，Euler/RK2/RK3 宏步，原守恒/字段门槛，单 rank 失败共同恢复 |
| A1：AMR 生命周期 | 将已验收的 Host 所有权事务与 CUDA StoreTransaction 对齐；明确 Current/Next/Scratch、接收预留、临时峰值、旧 view 和退休事件 | 一级/二级迁移、细化/粗化与连续演化；失败保留旧字段/拓扑/分配；旧设备资源等待所有消费者完成 |
| A2：应用调度与容量 | 在现有 DriverRegrid 内组织同胞、传播标记和选择可行 owner；有真实需要时直接调整原池容量与 handle 失效规则 | rank 数/层级/空分区逐项扩展；预算不足共同拒绝或回滚；查询和运行共用 ExecutionPreflight |
| A3：输出、重启与应用开放 | 复用科学序列化，增加 shard 集合、manifest 发布与重启完整性；分别登记已支持的物理配置 | 缺 shard、身份不一致、中断发布、重启字段/守恒及资源边界通过后，才开放相应应用组合 |

不另建 MPI 分配器、时间推进系统或影子 ownership。进程与 communicator
契约可以在原设施内适度集中。Host staging 先实现；device-aware MPI、跨节点、
多 GPU 与长程物理演化需要独立证据。数学公式、物理定义和数值门槛保持原样。

## G1 首个增量：同层字段传输见证

[现有 ExchangeKernels](../../src/cuda/hydro/boundary/ExchangeKernels.cuh)
增加可独立调用的 gather/scatter；原本地 phase 调用同一对函数，仍先快照再写回。
CUDA scratch 统一为现有 GhostExchange 的 cell-major 顺序：每个单元的
rho、三个 momentum、energy、enuc、species；双向对照之外另逐字核验发送包
是否符合原 Host MPI 顺序。该检查在原 field-major 排列上确实失败，修正后重跑，
原失败日志保留。只调整字段搬运顺序，不改变物理数值运算。

启动边界检查负操作数、空/不匹配 payload、字段数、乘法和 CUDA grid 溢出。
计划 lowering、地址/容量验证与生命周期仍属于调用方，低层 launcher 不伪装成
完整分布式执行器。

[真实双进程测试](../../tests/cuda/amr/test_cuda_mpi_staging.cu)
只为本 rank 分配设备块。跨 rank 路径为：

1. 同一非默认流上的 gather 与 D2H。
2. 完成事件确认 D2H 后，Host 缓冲进入 MPI。
3. MPI 完成后才提交 H2D 与 scatter。
4. scatter 完成后才使用下一轴 donor、复用缓冲或读回验收。

本 rank 的交换调用原 combined launcher，不经 MPI。三维周期拓扑按 X/Y/Z
顺序包含前一轴写入的角点 donor。独立 Host oracle 使用每一阶段的完整快照，
逐位核验所有字段、ghost 和未参与交换的槽，包括负零及 NaN payload。
维度 1/2/3、species 0/4/37、同层 level 0/2 共 18 个布局；每个布局三个槽、
三轮重复，共 162 次槽交换、每 rank 324 次 phase 对照。
level 2 在这里仍是同层布局，不是 mixed-level 验收。

[Host 测试夹具](../../tests/cuda/amr/CudaMpiStagingPlan.cpp) 使用普通 C++
编译器调用原计划构建器；避免 NVCC 12.8 对 defaulted C++20 comparison 的
链接限制。未改生产拓扑类型或数学实现。

首个提交 2bc272fd 没有把 MPI 插入生产 CudaBackend 的 ghost/residency 发布链，
没有执行跨 rank GPU Hydro 宏步。当时 G1 的 Runtime 接入及 collective 失败恢复
尚待完成；下节记录后续 Runtime 增量。测试夹具中的 Host 全域 oracle 只用于验收，不是生产 staging 方案。
应用 GPU MPI / MPI-AMR 预检继续关闭。

## 首个增量验收

服务器 H100-20C 上的 Release 与 Debug 双进程 CTest 均通过，无跳过；
每个构建覆盖上述 18 布局、162 次槽交换、每 rank 324 次 phase 检查。
每 rank 每个构建的通信字段 staging 为 7,408,512 字节，不包含测试 oracle
读回和元数据；不是性能结论。两个 rank 共享一张 GPU，不能推导多 GPU 或多节点。

受影响生产 CudaBackendExchange.cu 已分别按两种配置的真实编译命令编译。
629 项 tooling 全部通过且无跳过；CUDA OFF 与 MPI OFF 的条件注册均核对。
尚未重建整个 CUDA 应用，也没有 compute-sanitizer 结果。
源码、二进制、JUnit 与范围见
[结构化摘要](../../validation/backend/results/mpi-gpu-staging-20261112/summary.json)。
初始工具环境错误和报文检查失败的日志均保留，未删除失败项或降低门槛。

## G1 第二个增量：Runtime 同层边界接入

本增量复用原 GhostExchange 的 owner 目录、X/Y/Z 配方、cell-major 报文及
MPI_Alltoallv。新增的同步 storage 回调只负责 begin、gather、scatter，不持有
拓扑、字段或 communicator。原 Host 路径仍执行原字段循环；CUDA 后端在原
exchange_scratch 中准备切片，并在每次 D2H / H2D + scatter 后等待原流完成。
没有新增 MPI 内存池或设备 ownership 管理器。

DriverRuntime 使用现有 ledger 和 scheduler 完成边界发布。缓存查询由所有 rank
共同决定，任一 rank 需要刷新时，其他 rank 也参加。刷新前使旧 ghost 不可读，
保留 interior 版本和 token 高水位；只有全部轴及每 rank 的发布前检查成功才发布。
版本、slot、epoch 必须一致；completion token 属于各 rank 的本地时钟，不能因
不等量分块的上传次数不同而要求其数值相等。

G1 提交 9f655aac 当时只接受 Cartesian 同层边界。mixed-level 在任何 storage 回调前共同拒绝；
用户边界、GPU Hydro 宏步、reflux、设备迁移与应用开放仍由后续阶段单独验证。
GPU MPI 和 MPI-AMR 的 ExecutionPreflight 门槛未改。

[Runtime 双进程见证](../../tests/cuda/amr/test_cuda_mpi_runtime.cpp) 链接原
arch_driver_runtime 和完整 arch_cuda_backend。三块 X 根网格形成不等量 rank
存储；Host 镜像在上传后覆盖，所有字段、species、ghost 与其他槽通过独立设备
snapshot kernel 对照原串行 Host boundary recipe。另覆盖非对称缓存、单侧错误、报文容量、
存储 generation、禁止写 active cell、重叠目的区、交换失败后的重试，以及重复 Host
materialization 的缓存。

CPU 既有跨入口失败测试曾发现新增标识扩大公共报文造成 MPI_ERR_TRUNCATE。
修正保留原 18-word 公共头，在入口 tag 一致后再校验 storage/版本；失败日志
保留。CPU CI 追加 storage begin/gather/scatter 单侧拒绝、Host/Device 模式不一致、
mixed-level 拒绝，以及 ledger ghost 失效后的 token 高水位与 pending-transfer 检查。

首个提交 2bc272fd 的双方手动 CI 已通过：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43121730586)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43121734160)。
本增量单独记录构建、实机数据和 CI 状态，不沿用前一提交的成功状态。

## Runtime 增量验收记录

Release 与 Debug 均已完成完整 arch_cuda_backend / arch_driver_runtime 构建，
并在 H100-20C 上以两个 MPI rank 执行 Runtime 与原低层 staging 见证，无跳过。
Runtime 每个构建覆盖 18 个布局：1/2/3 维、species 1/4/37、outflow/periodic；
三个槽、两轮重复，共每 rank 252 次全状态对照、59 次双 rank 拒绝检查。
这里对照的是所有逻辑网格单元；Host materialization 另外验证对齐填充区保持未写入。
原低层见证继续通过 18 布局、162 次槽交换、324 次 phase 对照。

Runtime 边界调用的累计传输计数如下，两种构建一致。H2D 包括元数据，
D2H 只计边界调用内的字段回传；初始化、独立 oracle 读回和最终 materialization
不计入这张表。它是测试流量记录，不是扩展或性能结论。

| rank | H2D 字节（含元数据） | D2H 字节 |
| --- | ---: | ---: |
| 0 | 371,845,968 | 370,281,600 |
| 1 | 770,105,232 | 766,945,920 |

刷新后 cudaMemGetInfo 观测到的整卡最大已用量为 2,197,422,080 字节，
包含两个进程的 CUDA 上下文和测试分配；不是每 rank 用量，也不是瞬时峰值测量。
两个 rank 共用同一张 GPU，没有多 GPU 或多节点结论。迁移接收预留、容量耗尽
及瞬时峰值仍由 A1 的资源验收覆盖。

CPU Release/Debug、MPI ON/OFF 共 56 项相关 CTest 通过且无跳过；
追加 source-version 不一致用例后，四种构建的协议回归也再次通过。
629 项 tooling 全部通过且无跳过。CUDA OFF 或 MPI OFF 不注册 GPU MPI 测试。
已有 CUDA AMR exchange 与 regrid transaction 在两种构建下也全部通过；结果记入
[本增量结构化摘要](../../validation/backend/results/mpi-gpu-runtime-20261112/summary.json)。

以下测试开发失败记录保留：先于 Runtime 构造初始化分区；
串行参考调用原 Host recipe，保留生产 Runtime 的 communicator 校验；
独立 snapshot 按 Interior/Ghost 租约读取；materialization 对照逻辑单元，
另外断言 padding 未被写入。没有放宽数值门槛或删除有效字段检查。
生产缺陷 MPI_ERR_TRUNCATE 的原失败记录和修复后的四种 CPU 回归也保留。

本地证据位于 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-runtime-20261112；
包括命令、原失败、最终 JUnit、源码/二进制哈希及传输计数。
本增量尚未执行 GPU Hydro 宏步、mixed-level、reflux 或迁移；
没有 compute-sanitizer 结果，也未构建/开放完整 CUDA MPI 应用。
新提交 CI 在推送后单独触发，最终状态保存在同一证据目录。

## G2 的实施顺序

G1 完成后，先在原 ExecuteRemoteCoarseFinePlan 的请求/回复流程接入设备存储。
源 owner 使用现有 CoarseFineCellPlan 及 CUDA coarse/fine gather 生成最终 ghost
值；收到完整回复并共同通过检查后，目的 owner 再 scatter。这样保留原 interpolation、
restriction 和守恒配方，不需要给本 rank 建立远端设备块，也不回传整个流体状态。

先验收双 rank、二维五叶 mixed-level 拓扑的三个槽和角点，再接入现有 flux register /
reflux 与 Euler、RK2、RK3 的完整宏步。设备端单侧失败必须在下一次通信前共同
退出，失败恢复保留已接受的 interior、拓扑、池及 CUDA store。随后才将 Host
迁移/同胞合并事务接到 CUDA StoreTransaction，并处理接收容量与退休事件。
下节记录 ghost 交换的落实；完整宏步与迁移另行验收。

## G2-1：跨 rank GPU 粗细 ghost 交换（2026-11-13）

本增量使用原 ExecuteRemoteCoarseFinePlan 的请求/回复、owner 校验和完整性检查。
本地 donor 与远端请求的 donor 都通过原 CoarseFineCellPlan 及 CUDA gather 计算，
完成后回传紧凑的 6+species 字段包。目的 owner 在全部回复通过检查后，
复用 G1 的 scatter 写 ghost，再执行原二维角点补齐顺序。只为本 rank 分配字段。

原 CUDA coarse/fine lowering 由本地完整交换和源端 gather 共用；launcher 的
gather-only 参数必须显式传入。共享数学库及 CUDA 数值 kernel 主体逐字核对未变，
插值、限制、composition closure、几何权重和错误阈值均沿用原实现。

原 upload_initial_state 同时承担字段上传和 flux/reflux 准备，会把远端通量依赖
带进独立边界测试。现将通量准备明确为 prepare_device_flux_plans；完整应用及
原有测试仍在上传之后立即调用它，顺序不变。原全局拓扑 registry 让每 rank
在有细化块时一致拒绝尚未支持的分布式 Device flux/reflux 准备，
避免某个 rank 因本地通量计划为空而误认为已经就绪。边界测试单独验收状态上传
与 ghost 操作，并检查 flux/reflux 仍不可用；没有开放应用预检。

新增 mpi_cuda_mixed_2 与同层见证共用原 Runtime 测试文件，五叶网格先通过
已验收的 Host 细化事务构造。rank 0 持有一个 coarse leaf，rank 1 持有四个 fine leaf；
覆盖二维 Cartesian、species 1/4/37、outflow/periodic，共六种组合。
每种构建共每 rank 102 次全状态对照和 41 次双 rank 拒绝检查，
包括三个槽、非对称缓存、写入完成后单侧拒绝、源端无效密度、恢复重试、
Host materialization 与 padding。Host 镜像覆盖为哨兵，禁止从旧 Host 字段取得答案。

同层、active cell、未刷新槽、padding 继续逐位比较；
粗细 ghost 运算使用已有 test_cuda_amr_exchange 的 2e-13 相对尺度门槛，
另检查 species 有限且位于 [0,1]，没有放宽原门槛。
这是边界操作验收，不是守恒时间演化或 GPU Hydro 宏步验收。

失败记录保留在 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-mixed-20261113：
固定根网格构造限制、测试父状态不满足物理可接受性、初始上传耦合远端通量绑定、
rank 间通量就绪状态不一致，以及源端调用遗漏 gather-only 参数。
最后一项曾使旧 scatter 访问无效目的索引；修正为显式参数后重新执行完整实机矩阵。
这些失败没有通过删检查、放宽数值门槛或修改公式解决。

Release 与 Debug 的 GPU MPI、原 CUDA AMR exchange/regrid 共 10 项 CTest 通过且无跳过。
CPU Release/Debug × MPI ON/OFF 的 coarse/fine、exchange 与生命周期回归共 24 项通过；
629 项 tooling 通过且无跳过。CUDA OFF 或 MPI OFF 不注册新增 GPU MPI 用例。

G1 基线 9f655aac 的双方 CI 已在本轮核对全部成功：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43177651764)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43177664080)。
G2-1 新提交另行触发 CI，不沿用该结果。

源码、JUnit、二进制、通信字节与最终回归结果见
[本增量结构化摘要](../../validation/backend/results/mpi-gpu-mixed-20261113/summary.json)。
同一 GPU 上另有实验，本轮时长及 cudaMemGetInfo 总量不代表独占性能或本项目峰值。
数据和构建保留在服务器；本增量没有进行额外文件清理。

下一步 G2-2 接原通量捕获、跨 owner register 汇总和 reflux 提交：
先确保缺包/重复包/错误 owner/单侧计算失败不能提交，再分别验收
Euler/RK2/RK3 的跨 rank GPU 宏步。之后才进行设备迁移、重网格与输出/重启。
本次尚未执行这些步骤，完整 GPU MPI/AMR 应用仍未开放。

## G2-2a：GPU 面通量捕获、MPI 注册与原 CUDA reflux（2026-11-13）

这个增量在原 CudaBackend 中准备本地源面的紧凑缓冲，复用已有面捕获 kernel；
每个 Hydro stage 完成后，D2H 按原 FluxRegistrationPlan 的操作顺序生成原始值。
远端目的块不参与 Device lowering，也不分配远端流体存储。现有
FluxRegister::ApplyDistributedRegistrationStage 继续拥有 owner、配方、
阶段权重、收包完整性及累加顺序。粗网格 owner 将接受后的 register 面上传，
再调用原 CUDA reflux kernel。未新增 MPI 内存池、分配器或推进管理器。

原 amr_initial_flux 面缓冲在这里复用为每阶段的源面捕获区；与 RKL 初始算子缓存
并用会被拒绝。原 amr_flux_register 仍保存 reflux 输入。上传必须匹配原 Host
register 的拓扑和已完成阶段，新 Hydro stage、上传失败或一次 reflux 调用都会
使旧上传凭据失效。设备流完成后才能将包交给 MPI 或发布消费完成。

原 ExecuteDistributedReflux 增加实际 storage 消费回调。Host 路径仍执行原
CommitReflux；Device 路径先复用原几何/布局验证和公共 21-word 身份头，再调用
storage。Host/Device 入口混用在回调前共同拒绝；只有全部回调成功才发布完成。
回调异常不自动恢复已经写过的 Device 字段，调用者必须恢复快照才能重试。
因此 DriverRuntime 的分布式 flux 准备门槛、应用 ExecutionPreflight 均继续关闭。

新增 mpi_cuda_flux_2 使用原五叶二维 Cartesian 拓扑，两个 rank 分别拥有
一个 coarse leaf 和四个 fine leaf。species 1/4/37 × outflow/periodic 为六个布局。
对同一 Current 独立重复执行原 Euler stage，注册权重依次为 0、1/2、1/6、2/3；
它覆盖零权重和累加，但不是完整 RK2/RK3 时间演化。每份原始通量对照原 Host
HLLC/PCM 求解器，累加结果及最终 reflux 对照原 Host 实现，沿用已有
2e-13 × max(1, |a|, |b|) 门槛；ENUC、非目标槽及 ghost 保持逐位比较。
Host 镜像在捕获和注册期间覆盖为哨兵，reflux 对照输入仅在最后恢复，未重新上传。

失败用例覆盖单侧 Hydro 绑定缺失、报文缺值、NaN、错误 owner、重复阶段、
过期/重复捕获、错误完成阶段、过期上传凭据、入口模式不一致及上传完成后的
单侧拒绝。上传拒绝用例尚未执行 reflux kernel，不能替代“部分 Device 字段已写入”
后的全宏步恢复验收。CPU 回调见证首轮错误调用了受保护的串行入口；已修正为
测试专用独立存储使用原串行执行器，生产 MPI 入口保护保留，失败日志保留。

H100-20C 上 Release/Debug 的 GPU MPI 与原 CUDA AMR exchange/regrid 共 12 项
CTest 通过且无跳过；每种构建的新通量见证均通过 54 次对照和 198 次共同拒绝检查。
CPU Release/Debug × MPI ON/OFF 共 18 项相关回归通过，629 项 tooling 通过且无跳过。
CUDA OFF 或 MPI OFF 不注册 GPU MPI 用例。没有 compute-sanitizer 结果。

G2-1 基线 a786735b 的双方 CI 已核对全部成功：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43326173851)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43326178223)。
本增量推送后另行触发对应提交的 CI，不继承基线结论。
[结构化摘要](../../validation/backend/results/mpi-gpu-flux-20261113/summary.json)
记录 JUnit、二进制和源码哈希；原始证据及保留的失败日志位于
/home/ubuntu/projects/ARCH-mpi-evidence-gpu-flux-20261113。
后续 G2-2b 才把这条通量路径纳入原 Runtime 的 Euler/RK2/RK3 宏步及快照恢复；
之后依次验证 Device 迁移、重网格、容量和输出/重启。当前没有完整 GPU MPI-AMR、
多 GPU、多节点、长程守恒或性能扩展结论。

## G2-2b：原 Runtime 宏步与 Device 失败恢复（2026-11-13）

原 Runtime 的 HydroAttempt 现在同时保护 Host 与 Device 路径。CPU 保留原字段、
slot permutation、ledger、FluxRegister、边界上下文和控制器快照；CUDA 后端用原
DeviceStateStorage 和同一有序流保存三个槽。所有分配完成后才复制并发布快照。
失败时先排空流，恢复原物理分配与槽位，再恢复 Runtime 元数据；成功时释放快照。
没有独立的 MPI 时间推进器、内存池或 ownership 管理器。

DriverStages 继续调用原 Euler/RK2/RK3 scheduler。每个真实阶段执行 GPU 求解后，
按原 descriptor 权重把紧凑面通量交给原 MPI FluxRegister；旋转后的粗网格 Current
接受原 CUDA reflux。所有本地失败先共同结束，再进入下一次通信。最终 EOS 验证
在 Device 单元上调用原 state::validate_eos，只读回每块状态码，未改任何物理公式
或容差。三个槽的备份是设备内复制，不用于 Host 计算替代。

各 rank 的初始化上传次数不同；宏步开始及失败恢复时取已发出 scheduler 标识的
全局高水位，避免重用或把本地上传次数误当物理时间。实际 dt、时间、step、epoch、
species 和 Host/Device 身份仍必须一致。物理时间只在原控制器接受步骤后推进。
宏步内禁止重建 backend 绑定、替换 flux plan、改变拓扑、暴露未接受 Host 字段。

新增 mpi_cuda_macro_2 使用原五叶二维 Cartesian 拓扑、HLLC/PCM/IdealGas，
两个 rank 分别持有一个 coarse leaf 和四个 fine leaf。三种积分器 ×
species 1/4/37 × outflow/periodic 共 18 个布局，每个布局接受 16 个连续时间步，
穿插 15 种失败后在同一个 Runtime 重试，不重置字段。Current 逐字段对照原串行
CPU 积分器；周期守恒沿用 CPU 的 2e-11 绝对加 2e-12 相对门槛。
Host/Device 算术对照仍为原有 2e-13 尺度门槛。

失败覆盖真实 stage 写入后、reflux/rotation 后、无效密度与组分、通量凭据丢失、
提前改变物理时间、不同 dt、非法 solver、重复事务、强制 materialization、
重网格、重新绑定和设备 store/flux plan 替换。恢复验证三个 Device 槽的逻辑字段、
完整 Host 镜像逐位不变，另检查 ledger、通量凭据、边界上下文、repair、
控制器及存储 generation。每种构建的预期计数为 306 次字段对照和 270 次共同拒绝。

旧 mixed-level 测试的“所有分布式 flux 准备必须拒绝”属于已过时结构约束，
现替换为 stale topology identity 拒绝，保留未准备 register 的拒绝与全部字段检查。
CPU 原来的失败原因断言仅同步去掉 Host 专属措辞，22 类宏步失败和动态迁移/
重网格组合检查均保留。原数学库、物理目录、CUDA hydro/AMR 数值主体未修改。

故障测试开发时，Euler 最后阶段不执行输出 ghost 回调，原注入点未触发。
改用原 scheduler 已有的阶段完成回调，确认实际 kernel 执行后再注入失败。
所有原失败日志保留；未删失败项或放宽门槛。工具测试使用既有完整服务器环境，
系统 Python 缺依赖和 conda Python 缺 pidfd 的环境失败也单独保留。

Release/Debug 的 GPU MPI 与原 CUDA AMR exchange/regrid 共 14 项 CTest 通过；
CPU Release/Debug × MPI ON/OFF 的 residency、scheduler、flux/reflux 和完整宏步/
迁移/重网格组合共 22 项通过；629 项 tooling 通过，全部无跳过。
两种 GPU 构建均完成 306 次字段对照和 270 次共同拒绝。最终 JUnit 保存全部
18 个布局的输出，不沿用早期成功日志的截断摘要。

验收记录见 [结构化摘要](../../validation/backend/results/mpi-gpu-macro-20261113/summary.json)；
原始构建、失败、最终 JUnit 和哈希保存在
/home/ubuntu/projects/ARCH-mpi-evidence-gpu-macro-20261113。
基线 48958aa3 的双方 CI 已成功：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43333249921)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43333298110)。
新提交必须另行核对，不能继承基线结论。

此阶段开放的是原 Runtime 的 native 宏步路径，应用 ExecutionPreflight 仍关闭。
单张 H100 上两个 rank 的结果不代表多 GPU、多节点或长期扩展结论。下一步在
原 StoreTransaction 内拆分退休事件准备与不可抛异常的发布，让所有 rank
共同确认后再改变 ownership；随后验证迁移、重网格、接收容量、分布式输出和重启。

## A1-1：Device 所有权迁移与共同提交（2026-11-13）

复用原 Runtime 的所有权事务与逐叶二进制协议，将 Host 专属名称改为
migrate_leaf / migrate_leaves / coalesce_siblings。CPU 路径和容量检查保留；
Device 路径在发送方读取真实的三个 GPU 槽，完整包含七类字段、ghost 和 padding，
不把旧 Host 镜像发布成有效状态。接收字段落入原 MemoryPool 的候选块，随后
上传候选 Device store；未迁出的本地块在 GPU 内复制。Host repair 元数据沿用
原包格式，Runtime controller 保持物理时间与 repair 累计的所有权。

原 DeviceBlockStoreLifecycle / StoreTransaction 拆分为准备、不可抛异常发布和
退休三个步骤。所有 CUDA 分配、事件记录、流完成检查和候选 flux/reflux plan
均发生在准备阶段；所有 rank 确认成功之后才共同切换 Device store、Host topology、
storage generation 与 ledger。发布后经过 MPI acknowledgement 再释放旧存储。
准备后放弃也销毁候选事件与分配，旧 store 和句柄继续有效；单进程原调用仍通过
同一三个步骤完成。没有新建 MPI 存储管理器或另外一套时间推进机制。

mpi_cuda_ownership_2 使用原五叶二维 Cartesian 案例和已演化字段，测试
Euler/RK2/RK3 × species 1/4/37 × outflow/periodic 共 18 种组合。
每种组合在同一个 Runtime 上完成 10 次迁出/迁回、6 个接受的物理时间步，
并分别在保留接收空间、部分字段收到、拓扑激活、Device 发布准备完成和
最终 ready 阶段注入单侧失败。失败后的 Device 三槽、Host 镜像、ledger、
flux receipt、控制器时间和旧 storage lease 均核对；成功后所有旧 Device lease
必须失效，候选和退休资源计数归零。所有物理字段继续对照原串行 CPU 宏步，
容差与周期守恒门槛不变。三个物理槽的内容被保留；新 ledger 仍只发布已接受
Current，未把 Next/Scratch 擅自提升为新的可读时间状态。

测试每个 rank 的原池容量为 6，合计 12，与全局 max_blocks 一致。旧固定拓扑
fixture 每个 rank 各设 12 的安排不能用于迁移；第一次运行被原容量门槛拒绝，
修正的是 fixture 的分摊容量，生产检查没有放宽。Host staging 的额外临时材料
仍为发送方的一份三槽叶子影像和原逐叶 packet；其设备来源读回完成后才发送。

旧 scheduler 源码结构检查同步接受 Host/Device 的显式 side 参数，仍要求一次
真实 scheduler witness，禁止用 block UID 作为版本。存储计数断言显式先读取
snapshot 再逐字段默认比较，原计数要求不变；首次不一致日志和随后通过结果都保留。

Release/Debug 共 16 项 CUDA 与 store 回归、CPU Release/Debug × MPI ON/OFF
共 26 项回归，以及 629 项 tooling 全部通过，没有跳过。每种 GPU 构建均完成
18 个布局、306 次字段对照和 90 次共同拒绝。这里的时间来自并发开发回归，
不作为性能样本。

本阶段的发布验收结果由
[结构化摘要](../../validation/backend/results/mpi-gpu-migration-20261113/summary.json)
记录。原始日志在 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-migration-20261113。
上一阶段 2039f77c 的双方 CI 已全部成功：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43347150374)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43347162252)。

当前只新增 native Device 所有权迁移证据。动态 refine/coarsen 的 Device MPI
组合、空 rank、应用调度与初始化、分布式输出/重启仍需分别验证；
应用 ExecutionPreflight 继续关闭。单张 H100 的两进程结果不扩展为多 GPU、
多节点或性能结论。下一步把原 Device 重网格和 GhostExchange 接到上述共同提交边界。

## A1-2：跨 rank Device 细化、粗化与继续演化（2026-11-13）

原 DriverRuntime 重网格事务现在以 Host/Device side 选择已有存储。原 Device
indicator 产生标记，原 RippleSweep 传播跨 rank 二比一约束，原迁移计划执行
prolongation/restriction。新拓扑只在候选 Device store 中完成 Current；原
GhostExchange 通过同一 gather/scatter 与 coarse/fine 配方访问候选存储，
没有把旧 Host 镜像误作设备权威状态。所有 rank 完成 ghost、ledger 和事件准备后，
才共同切换原 tree、store、handles 和 ledger，再退休旧分配。

串行 Device 重网格、MPI 重网格和所有权迁移共享 Runtime 内部的一处候选绑定与
flux/reflux plan 准备。后端只新增接受候选存储参数的原操作重载，没有新建通信、
分配或时间推进管理器。仅对“远端拓扑已变而本地叶子不变”的候选允许重新绑定；
串行 no-change 的原保护仍保留。

新增 mpi_cuda_regrid_2 覆盖 Euler/RK2/RK3 × species 1/4/37 × outflow/periodic。
从五叶 mixed-level 状态继续演化，实际密度指标使全域叶数依次为 20、8、2、5。
期间把一个 level-two 叶子迁到另一 rank，再通过原 coalesce_siblings 合并兄弟所有权；
同一 Runtime 完成五个接受的时间步及一次共同 no-change 重网格。
串行 CPU 参考使用原重网格迁移和宏步，不重置物理字段或时间。

每个布局在两侧 rank 分别注入七个阶段的失败，四轮共 56 次；另保留原
sum-of-pool-capacities 对 global max_blocks 的拒绝。每种构建共 234 次字段对照、
1,026 次共同拒绝。检查包含 Device 三槽及 padding、Host 镜像的原指针与逐位字段、
邻居描述符、repair、ledger、FluxRegister、控制器与单调编号。拒绝后旧 lease 仍有效，
成功后失效；候选、接收预留与退休计数归零。Current 之外的槽不被误发布为有效状态。
算术门槛仍为 2e-13 尺度，周期守恒仍为 2e-11 绝对加 2e-12 相对。

原串行 oracle 在重新采用 handle 后曾保留旧 neighbor endpoint，首轮被身份检查拒绝。
修正为调用原 UpdateNeighbors 重新绑定 oracle 描述符；生产身份保护未放宽，
原失败日志保留。数学、物理、CUDA hydro/AMR 数值主体均未修改。

最终回归包含 Release/Debug 的 CUDA MPI 与 store/scheduler 检查、原 CUDA AMR
exchange，共 22 项；CPU Release/Debug ×
MPI ON/OFF 共 26 项。另有 629 项 tooling，均通过且无跳过。
额外 CUDA ON / MPI OFF 的完整后端构建尚未完成，未计入执行通过数；
已保留完成的对象缓存，将在 A2/A3 接口整合后继续最终版本构建。
完整命令、失败记录、JUnit 和哈希保存在
/home/ubuntu/projects/ARCH-mpi-evidence-gpu-regrid-20261113；
[结构化摘要](../../validation/backend/results/mpi-gpu-regrid-20261113/summary.json) 随提交保存。

A2 衔接诊断另已复现“接受宏步 → Device 状态读回 → 重网格”的编号不一致拒绝：
不同叶数的本地 transfer 发出了不同数量的调度 token。该路径尚未在本阶段开放；
后续会在事务入口复用已有高水位同步并加入真实顺序回归，不改变物理时间/版本检查。
复现材料保存在 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-application-20261113。

A1-1 基线 f9f21f82 的双方 CI 已全部成功：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43353542437)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43353545956)。
本次新提交仍单独触发并核对对应 CI。

此处验收的是二维 Cartesian、level 0/1/2、非空 rank、同胞共址且无 sources/user BC
的 native 生命周期。应用根网格启动、自动所有权策略、输出集合与重启继续由 A2/A3
接入和验收；应用预检尚未开放。单张 H100 上的双进程不代表多 GPU、多节点或扩展性能。

## 服务器资源与恢复

代码、构建、测试和证据位于 gpu-273312；Windows 仅发送控制命令。
CUDA Release/Debug 分别使用 build-mpi-cuda-release、build-mpi-cuda-debug，
配置独立 ARCH_RUNTIME_OUTPUT_DIRECTORY，不覆盖已有 CPU 构建。

2026-11-12 这一轮仅归档并移除两组过期 MPI 展开副本：

- ARCH-mpi-evidence-multidim-20261101：4,676 个文件。
- ARCH-mpi-evidence-optimization-20261101/regression：4,602 个文件。

9,278 个文件全部在服务器压缩保存、逐文件 SHA-256 读回核对，并实际恢复
每组最大文件比较哈希。删除前重新核验原文件内容和身份，未触碰当前工具链、
基线二进制、其他实验或 Git 历史。备份不是 Git 推送的替代说明，
而是包含原始字段/日志的独立完整 tar.gz。

备份、manifest、恢复验证与逐文件删除日志保留在
/home/ubuntu/projects/ARCH-mpi-storage-20261112。
多维归档 SHA-256：
42c15f288a532d694af647aa3093b019a4311dc3a96a52647e97a659d72b0e01。
回归归档 SHA-256：
ec57fab3889ee96777e81883d1acf54be981166f76c9cfb997c862ed55c5be9c。
恢复多维归档到 /home/ubuntu/projects；回归归档顶层为 regression，
应恢复到 /home/ubuntu/projects/ARCH-mpi-evidence-optimization-20261101。
先检查目的地不存在或为空，再解包；按相应 manifest 重新验证。
清理收据的可用空间从 10,931,126,272 增为 17,386,180,608 字节；
并发项目可能影响该磁盘观测，实际删除文件与压缩大小另有完整记录。

## 2026-11-13 旧构建清理

按用户要求，在继续通量开发前完成旧产物清理。八、九月份 19 个旧目录中的
693 个未被 Git 跟踪的 ELF、静态库和对象文件，逻辑大小 10,127,341,636 字节，
压缩保留为 4,304,451,534 字节。整个归档逐文件读回核对 SHA-256，实际恢复最大
成员核验后，重新检查源文件内容、身份和进程使用情况，再按清单逐文件删除。

清理前后的源码 HEAD、未提交状态和 diff 哈希一致；当前 MPI 构建、工具链、
原始实验数据、未提交源码及唯一归档均保留。没有整目录递归删除。
此前退役清单中的安装归档已不存在，本轮没有重复处理这些包。

删除收据观测可用空间从 15,248,486,400 增至 31,803,547,648 字节，期间有其他
任务的磁盘变化，也存在 XFS 共享，不能将这一差值全部归因于本次清理。
完整清单、归档、恢复说明和删除日志保存在
/home/ubuntu/projects/ARCH-mpi-storage-20261113；
[清理摘要](../../validation/backend/results/mpi-storage-20261113/summary.json) 随源码发布。

## A2/A3 首个输出增量：根网格、集合发布与原生重启（2026-11-13）

原根网格入口可建立二维 Cartesian、level 0..2 的非空 MPI 分区。原 Driver
延迟初始化顺序被纳入见证：先完成 Host 初始细化，再建立 Device store，
随后在原 Runtime 上连续执行宏步、读回、细化与粗化。拓扑采用前的本地
边界计划、观察记录与分配失败先共同确认，复用原 registry 提交边界。

真实读回曾使不同叶数的 rank 发出不同数量的本地 transfer token。现在迁移、
重网格和宏步复用同一调度时钟高水位同步；物理时间、已接受版本、epoch 和 dt
仍必须严格一致。宏步内部单侧 materialize 的拒绝保持本地抛出，由已有宏步
协调失败，避免在错误路径中额外进入 collective。

DriverIO 调用原科学 HDF5 序列化。每次输出先写入同目录 UUID staging，
各 rank 的原生文件统一为 rank-N/state.h5。manifest 记录完整 rank 集合、
叶数、字节数、SHA-256、根域、逻辑所有权、步数、时间以及原正式身份。
所有分片完整后才以不可覆盖的原子重命名发布 .collection；失败保留 staging，
不推进输出序号，不覆盖旧集合。该保证是运行期间的完整可见性，不宣称断电持久性。
原 OutputPath 现在统一拥有原绘图文件名规则，保留求解器名称。

原生恢复先验证集合及本地容量、所有权、时间和 controller 一致性，再调用原
checkpoint 科学检查和 restore 流程。新 Runtime 重建句柄、真实 EOS/ghost 与
Device 存储。仅恢复 Current；Next/Scratch 仍由原推进器建立，不假装保存了
未提交的时间状态。重启限相同 rank 数和共享输出文件系统。

Release/Debug 各自完成 2、4 rank × Euler/RK2/RK3 × species 1/4/37 ×
outflow/periodic 的根启动与 checkpoint 矩阵。每种构建的 checkpoint 见证
合计 432 次字段对照、32 次共同拒绝；包含首个宏步前保存、两侧 rank 的四阶段
发布失败，以及缺失、损坏、交换分片、错误域/拓扑/时钟和重新计算校验和后的
非法物理字段。恢复后继续三个 Device 时间步及一次重网格，与连续 Device
原生字段逐位一致，并继续对照原 Host 推进器和原周期守恒门槛。

手工见证曾使用不存在的 HighFive read_raw 接口、无效的小数事件数，以及缺少
组分布局的初始 repair 行。修正限测试夹具，初始 repair 重建前明确断言为零；
原科学校验没有放宽。真实 CPU 应用另发现绘图文件名包含 solver，发布层漏算
这一部分；现由同一原文件名函数解决。全部失败日志保留。

基础回归为 68 项构建/CTest 组合；对初始输出与文件名修正另执行 4 项 checkpoint
复验，全部通过，无跳过。输出集合单元检查包含 86 次拒绝；该项加入原 CI 的
CPU 与 MPI ON/OFF 完整性门槛。629 项 tooling 通过。原固定网格生产脚本的
21 项对照保持逐位一致，并保留 7 项启动拒绝；reader 同时支持新集合和
已封存的历史/串行文件。数学、物理公式和验收容差没有修改。

证据与逐文件档案在 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-application-20261113；
[结构化摘要](../../validation/backend/results/mpi-gpu-checkpoint-20261113/summary.json)
随源码保存。原生 GPU checkpoint 的 producer 身份明确标记为合成夹具；
CPU 应用输出则使用真实已加载配置和正式身份，二者没有混作应用 GPU 验收。

此增量仍保留应用 GPU MPI/AMR 与重启预检。下一步接入实际应用的共同启动身份、
集合恢复和支持矩阵，并验证迁移后保存、恢复后同胞共址与重网格的组合。额外
CUDA ON/MPI OFF 构建仍需完成。单张 H100 证据不扩展为多 GPU、多节点、长期
物理演化或性能结论。

## A3：正式应用入口与 GPU/CPU MPI-AMR 组合（2026-11-13）

本增量将已经验收的原生 Runtime 路径接入正式应用。ExecutionPreflight 仍是
查询与运行共同使用的准入位置：固定 Cartesian 1/2/3 维，动态 Cartesian
二维 level 0..2、lrefinemin=0、非空 rank、内置 outflow/periodic/reflecting
边界、无 burn/diffusion/gravity 和 Jeans 指标。重启必须指向已发布的
.collection，采用相同 rank 数及共享输出文件系统。同胞共址限制保留；
本增量没有新增自动负载均衡器，也未移除其他维度、层数和空分区的保护。

原生后端选择不再被 MPI 强制改成 CPU。显式 CUDA 使用原设备可用性与绑定
检查；Auto 使用原选择过程。程序在创建输出和网格前共同检查实际可执行文件、
有效配置、EOS 及最终后端身份。各节点程序不同、某侧看不到 GPU、Auto 在
不同 rank 选择不同后端，均共同结束。预览查询仍由单进程提出目标 rank 数。
正式输出中的 SourceIdentity 用于逐片回读实际后端和可执行文件 SHA-256，
不以命令行请求本身代替实际执行身份。

应用 CPU AMR 首个宏步暴露了旧 FluxRegister 延迟分配顺序的问题：快照已经
冻结后，积分器才准备 species arena。现在在原 HydroAttempt 快照及冻结之前
调用同一个 EnsureSpecies；保留所有事务互斥和回滚检查。没有改时间积分、
插值、限制、reflux、EOS 或其他数学/物理实现，没有另建 MPI 管理器。

实际 IdealGas Sedov 二维应用的 CPU、CUDA 各 54 组完成：
Euler/RK2/RK3 × PCM/MUSCL/PPM × 三类边界 × 2/4 rank，每组 24 步。
每组包含七个原生 checkpoint 对照和一次中途恢复继续演化；共 756 次
checkpoint 对照、108 次逐位一致的原生继续演化。另有 CPU、CUDA 各一个
4-rank RK3/MUSCL 周期案例执行 512 步；采样叶数从 38 到 50 再到 62，
覆盖实际重网格、输出和恢复。两类后端均继续满足原字段及周期守恒门槛。
这两个有界 512 步案例不代表长期物理应用或扩展性能验收。

固定版本复验使用服务器上冻结且读回核验 SHA-256 的实际程序。首轮 GPU
矩阵曾在第 28 组因并行构建覆盖串行参考程序而中断，前 27 组结果单独保留；
最终两套 54 组矩阵全部使用冻结版本重新执行，不将中断样本算作完整通过。
最初使用二维 Sod 的夹具违反原 Sod 一维定义，改用原 Sedov；没有修改模型。

原生 checkpoint 组合现在在保存前实际迁移一个二级叶子，恢复后执行同胞
共址、粗化、重网格并继续宏步。首个宏步前的 checkpoint 检查保留。
恢复失败测试还会重新计算文件和拓扑校验和，再制造缺叶、越界、祖先重叠、
重复 owner 和 rank 数不符，要求由各自原完整性检查拒绝且不发布科学输出。
原字段门槛为 2e-13 × max(1, |a|, |b|)，周期守恒为
2e-11 绝对加 2e-12 相对，同后端恢复继续演化要求原生字段逐位一致。

CUDA capability 单元曾在 main 之前崩溃：它的 RPATH 加入了编译器 sysroot
libc 和 CUDA driver stub。现仅将实际 CUDA::cudart 所在目录加入该测试的
RPATH；原对象独立重链接诊断及 Release/Debug 正式测试均不再需要预加载。
CUDA ON/MPI OFF 构建另遇到 GCC 13 默认 libstdc++ 不提供 HDF5 所需的
CXXABI 符号，服务器构建显式选择已有且确实提供该符号的兼容运行库。
没有忽略未定义符号，没有改浮点选项，构建内存保护没有触发。

上一输出阶段 464c927b 的双方 CI 已全部成功：
[朋友仓库](https://github.com/Shiro-Akane/ARCH/actions/runs/43367675297)、
[自有仓库](https://github.com/Arsenic-er/ARCH/actions/runs/43367678595)。
该阶段最初遗漏了 output_collection 的 CTest 选择，已补齐并重跑两个
MPI 开关的覆盖完整性检查。A3 提交需要另行触发并核对对应 CI。

### A3 本机服务器验收结果

本轮 80 项 CTest 全部通过且无跳过：CUDA MPI ON Release/Debug 各 18 项，
CPU MPI ON Release/Debug 各 11 项、MPI OFF 各 8 项，独立 CUDA MPI OFF
6 项。两种 CUDA MPI 构建各完成 540 次迁移/恢复字段对照和 32 次共同拒绝；
每个 rank 数的 18 个布局都包含保存前迁移和恢复后同胞共址的见证。

四种应用构建的 20 项预检 API 测试通过。CPU 固定网格保留 21 项逐位对照和
7 项拒绝，多维补充 28 项逐位对照和 3 项拒绝。GPU 固定网格覆盖一至三维：
32 个执行结果满足原 CPU 对照门槛，其中 MPI ON 的 1/2/4-rank 结果与
独立 CUDA MPI OFF 程序完成 24 项逐位对照；另有 3 项准入拒绝。
Debug 正式 AMR 应用的保存、恢复和继续演化也通过。启动身份 3 项拒绝、
重新计算校验和后的重启拓扑 5 项拒绝及 629 项 tooling 均通过，无跳过。

CPU/GPU 的 54 组矩阵与两个 512 步案例，共 4,230 个已发布分片被独立回读，
后端和实际程序 SHA-256 均匹配。嵌入程序的源码清单也逐项回读：所有生产
源代码均匹配当前工作树；冻结的 CUDA MPI ON 主程序唯一清单差异，是之后
修正的独立 capability 测试 RPATH 所在 CMake 文件，该单元已单独重建验证。
详细身份、比较摘要、原失败、最终日志和命令见
[结构化摘要](../../validation/backend/results/mpi-gpu-application-20261113/summary.json)。

证据位于 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-launch-20261113。
原生字段及应用输出保存在服务器，归档逐成员 SHA-256 回读后，再实际恢复
最大成员验证；没有用 Git 推送代替这些未跟踪材料的保全。最终发布提交、
两边远端引用及对应 CI 的结果由该目录 publication.json 单独记录。

当前是 IdealGas Hydro 的有界端到端应用验收。更广 AMR 的后续工作仍包括
通用族坐标与层级、三维粗细边/角交换、局部容量与同胞安置，以及空 rank
生命周期；其他 EOS 和物理源项也需各自验收。先复用原串行数值配方进行原生
对照，再调整具体准入条件，不直接删除保护。若确需改变数学实现，先列出
具体改动及依据供审核。设备实测仍仅为同一张 H100-20C 上的多个进程，不代表
多 GPU、多节点、device-aware MPI、断电持久性、sanitizer 或性能扩展结果。
本分支暂不合并 main，后续增量继续复用同一分支。

## A4：一维／二维三级细化与实际应用复验（2026-11-13）

正式 MPI-AMR 准入扩展到 Cartesian 一维／二维 level 0..3，lrefinemin=0。
固定网格三维支持不变；动态三维、空 rank 和物理源项仍由原预检拒绝。
同胞定位按实际维度建立子块集合，一维不再使用二维的四子块约定。
原池仍按 rank 分配容量；迁移接收预留、临时峰值、旧 lease、三个状态槽及
共同提交顺序继续由原 Runtime、MemoryPool、DeviceBlockStore 管理。
没有新增 MPI 管理器，也没有修改数学实现、物理定义或验收门槛。

新增原生见证覆盖一维／二维、2/4 rank、Euler/RK2/RK3、1/4/37 species、
流出／周期边界，共 72 个三级细化配置。Release 与 Debug 各完成 1,080 次
字段对照、72 次提交前故障拒绝；每个配置均实际达到 level 3，检查失败后
原 handle、拓扑、全部设备槽、驻留记录和物理时钟保持一致，再完成叶迁移、
同胞共址、逐级粗化回根网格及继续演化。原二维二级见证与 checkpoint 组合保留。

正式应用采用原 Sod 一维和 Sedov 二维模型。CPU/CUDA × 一维/二维的四套
54 组矩阵全部通过，覆盖三种积分器、PCM/MUSCL/PPM、三类内置边界及
2/4 rank；共 216 个案例、1,512 次 checkpoint 对照和 216 次逐位一致恢复。
每个案例均确认实际到达请求的最深层。另有四个 4-rank RK3/MUSCL 周期
案例执行 512 步，均发生拓扑变化并满足原守恒门槛。加上新旧层级兼容性和
实际 Debug 程序冒烟，合计 232 个应用案例、1,628 次 checkpoint 对照及
232 次逐位一致恢复。所有应用 CPU 参考均是此前冻结的独立 MPI OFF 程序。

全部应用样本的最大缩放字段误差为 0。此处为实际测量；原生 Runtime
见证仍按原 2e-13 × max(1, |a|, |b|) 门槛验收，未将它的通过等同于零误差。
周期守恒仍要求 2e-11 绝对加 2e-12 相对；没有降低物理门槛。512 步属于
有界重网格／恢复演化检查，不构成长时间物理模拟或性能扩展结论。

本轮 88 项独立构建/CTest 组合全部通过，无跳过：CUDA MPI ON Release/
Debug 各 22 项，CPU MPI ON 各 11 项、MPI OFF 各 8 项，CUDA MPI OFF
6 项。四种构建的 20 项预检 API、原固定网格逐位／字段对照、启动身份
3 项拒绝、重算校验和后的重启拓扑 5 项拒绝及 629 项 tooling 全部通过。
CI 原 MPI job 增加一维和二维 level 3 的实际启动、输出与恢复冒烟。

早期一维迁移测试的端点辅助函数仍写死维度 2，导致预期的提交前故障没有
实际触发；生产路径正确拒绝了无效端点。辅助函数改用运行配置维度，并
明确断言注入确实到达提交前边界后，完整重跑通过。原失败日志保留。

程序、命令、每例摘要、原始字段、构建身份和源码清单均在服务器保存。
8,628 个已发布分片逐片回读实际后端和二进制 SHA-256；候选程序嵌入源码清单与当前生产源码
一致，独立串行参考清单对应其冻结的 67acd3f9。归档逐成员核对 SHA-256，
并恢复最大成员核对；原始文件仍保留。具体数字和完整样本索引见
[结构化摘要](../../validation/backend/results/mpi-gpu-amr-dimensions-20261113/summary.json)。
证据目录为 /home/ubuntu/projects/ARCH-mpi-evidence-gpu-amr-dimensions-20261113；
最终提交、双方远端引用和对应 CI 另记于该目录 publication.json。

仍只有单张 H100-20C 供多个 rank 共享；没有多 GPU、多节点、device-aware
MPI、sanitizer 或性能扩展结论。继续复用 MPI/gpu-amr-integration 分支，
GPU 增量暂不并入 main。下一步先完成三维八子块定位与粗细面之后的边／角
补全见证，再进入实际三维应用、深层和容量／同胞安置等剩余生命周期验收。

## A5：三维粗细交换、八子块迁移与应用矩阵

本轮候选将同一 Cartesian MPI-AMR 路径扩展到三维 level 0..3。八子块定位
同时处理 X/Y/Z，粗化族坐标使用各方向的父级逻辑坐标。原同级面交换和粗细面
交换完成后，先补齐含两个 ghost 坐标的边，再补齐含三个 ghost 坐标的角；
Host 与 CUDA 执行相同配方，MPI 仍使用原 Host staging 和原通信入口。
这不是任意粗细对角 stencil、MPI diffusion 或 device-aware MPI 的验收声明。

内存仍由原池及 DeviceBlockStore 管理。宽支撑三维三级输入曾在每 rank 512
槽时触发真实本地容量拒绝；将该测试容量增至 1024 后，2/4-rank 宽支撑压力
样本分别通过，最拥挤 rank 达 645 个叶块。37-species 的完整布局矩阵另使用
有明确局部峰值余量的紧支撑输入；两类样本分别保留，不用小输入代替宽支撑
资源边界证据。尚未据此开放自动扩容、空 rank 或任意层数。

当前验收顺序如下：

1. Release/Debug 的 1/2/3 维、2/4-rank 原生三级细化矩阵：跨 rank 粗细面、
   三个设备状态槽、实际提交前故障、旧 lease/时钟回滚、迁移、同胞共址和
   逐级粗化回根网格。
2. 三维正式 CPU/CUDA 应用各 54 组原 24 步案例，检查原生字段、周期守恒、
   完整输出集合及中途重启逐位继续；另补层级兼容、Debug 和 512 步拓扑演化。
3. 受共同 halo 配方影响的原串行 Cartesian/曲坐标 AMR 回归、MPI ON/OFF、
   启动身份、损坏重启、工具链及对应提交的双方 CI。全部结果完成后再更新
   本节的验收数字；此计划不等同于完成记录。

正式应用参考按冻结的串行程序 SHA-256、完整科学配置和线程设置复用。
缓存发布前保留原始 HDF5/日志，检查字段 native bits 的 NPZ 往返一致性，
完整归档逐成员读回并恢复最大成员；每次复用重新校验身份、归档和数组哈希。
每个 MPI 案例仍独立执行字段、守恒、输出和重启检查。默认不使用缓存，也不
删除原始数据；只有显式选择归档后，才移除已经验证保全的重复展开文件。

服务器只有一张 H100-20C vGPU。本轮 Compute Sanitizer 12.8.93 的真实
memcheck 启动被 GPU debugging features are disabled 拒绝，普通运行通过
不能代替该项。宿主机提供方需开启该虚拟机的 GPU 调试能力或提供允许检查的
GPU 环境；项目内没有绕过该限制。多 GPU、多节点、完整物理源项、不同 rank
数重启及更广资源生命周期仍各需独立验证。分支继续使用
MPI/gpu-amr-integration，当前未将 GPU 增量并入 main。

### A3 展开副本退役

为本轮三维证据腾出空间，重新验证 A3 原始归档全部 33,725 个成员，并实际
恢复最大候选 HDF5 文件后，删除了 16,611 个重复 HDF5 展开文件，逻辑大小
11,616,861,203 字节。完整归档、原始 manifest、日志、配置与冻结二进制保留，
原封存记录内容未改；其 source_data_retained 字段描述封存当时状态。
当前展开文件的保留情况由外部退役收据补充，恢复时按其 source/member 映射
从同一归档取回原字节并核验 SHA-256。归档中 788 个位于 A3 目录之外的旧
原生测试条目不在删除范围，A4 与当前 A5 也未清理。

清单、重新读回、恢复样本及逐文件删除记录位于
/home/ubuntu/projects/ARCH-mpi-storage-20261113/retire-a3-hdf5。

### A5 Debug 身份校验耗时

CUDA Debug 完整程序包含约 339 MB 字节，两个 rank 对各自真实可执行文件做
身份哈希后，一次已知非法启动的拒绝耗时 32.21 秒。保留原 30 秒启动检查，
采用标准 objcopy 将调试符号单独保存；原完整程序也继续保留。核对入口、
机器类型、33 个已分配代码/数据段及 7 个调试信息段字节完全一致后，约
224 MB 的程序在 22.16 秒内完成同一拒绝。后续 Debug 应用检查使用该程序与
单独符号文件；这项处理未重新编译、改变优化选项、修改数学或省略身份校验。
完整 API 与实际演化结果仍须由本轮后续记录确认。


### A5 中间结果与运行恢复（2026-11-17，尚未闭合）

CPU 的三维 54 组应用矩阵及 4-rank、512 步 RK3/MUSCL 周期长程案例已通过。
这 55 个案例共完成 395 次 checkpoint 字段比较及 55 次逐位一致重启续算；
字段比较最大缩放误差为 0。512 步案例保留 17 个 checkpoint，实际观察到
两种拓扑，最大守恒漂移为 4.174178364069192e-17。该结果仍是有界演化验证，
不等同于所有长时间物理演化均已验收。

GPU 原生 Release 矩阵完成 108 个布局。Debug 原分组 CTest 的两组三维
测试触及每组 14,400 秒时限，日志中完成 104 个布局；缺少的四个
RK3/37-species 配置随后用同一冻结二进制逐例运行，每例均完成 15 次字段
对照、一次实际提交前拒绝及原生命周期检查。因此当前有 108 个 Debug
布局的通过证据，但原分组 CTest 的超时结果仍保留，不改写成整组通过。

另有 CUDA MPI ON Release/Debug 各 22 项与 MPI OFF 6 项底层回归通过，
以及三种 CUDA 构建的 15 项预检 API 检查通过。后续固定网格回归最初在
5-rank 紧容量案例启动前被 MPI 拒绝：运行脚本只分配了四个 CPU 核。
将本组测试的 CPU 列表修正为 0-7 后，原完整测试通过，包括 5 rank
分摊总共八个池槽的资源约束、逐位字段对照和原失败处理检查；没有使用
超额绑定或更改物理门槛。三维 CUDA 应用矩阵及余下共同路径验收继续运行，
上述通过项不能代替尚未完成的项目。

HAKUSAN 的 A100 平台探测已经实际运行 memcheck、initcheck、synccheck 和
racecheck，均报告零错误；这证明检测条件可用，尚非 ARCH 本体检测结果。
计算节点是 Ubuntu 20.04 / CUDA 12.8，不能直接沿用登录节点的 CUDA 13.3
配置。已在学校服务器安装兼容工具链并提交原生 ARCH 检测作业；通过前仍
不宣布 sanitizer、跨 GPU 或跨节点验收。原服务器的 GPU 调试限制未绕过。
完整命令、逐例日志与恢复记录保留在本轮服务器证据目录。

### A5 原 GPU 服务器数值验收与检测修复（2026-11-17）

修复前冻结候选的原 GPU 服务器队列已完成。54 组 CUDA 三维短程包含
378 次 checkpoint 字段比较、54 次逐位续算；另有六组维度/层级/Debug
兼容案例（24 次比较、六次逐位续算）和五种错误重启拒绝。512 步长程
有 17 次比较，最大 scaled error 为 0，重启逐位一致，出现两种拓扑，
最大守恒漂移为 4.174178364069192e-17。CPU 对照的 54 短程加长程
共 55 例、395 次比较和 55 次逐位续算通过。共享科学回归 30/30；
连同原生、API、固定网格等，后续回归共 40 个命令组通过。

Release/Debug 三维 CTest 分别 36/36 通过，覆盖 2/4 rank、三个积分器、
1/4/37 species 与两种边界，共 1080 个比较见证、72 个集体拒绝见证。
原两个 Debug 大组的超时结论和日志仍然保留；本结果来自同一程序的
单布局入口，每项仍保留 14,400 秒保护及全部数值断言。注册重排未改变
原生二进制。旧冻结应用的 551 个不同源码输入当时仅 CTest 注册文件不同，
来源连续性记录保留于 gpu-server-closure-1。后续旧原生二进制及将要修改的
源码又在 gpu-slot-initialization-1/baseline-verification.json 核验封存。

学校 A100 作业 1025251 的 ARCH 二级网格 memcheck 实际通过：两个 rank
均为零错误、零泄漏。但随后 initcheck 在 read_ownership_slots 路径报告
未初始化显存读取，两个 rank 的未完成日志各包含 100 条报告，最终退出
124。因此这次结果不是单纯性能超时，也不能据此关闭完整检测验收。
原报告、调用栈、二进制和失败现场保持不变。

代码核对发现：启动仅上传 Current 的逻辑网格单元；所有权迁移与回滚却
复制三个状态槽的完整分配，包含行填充与未启用的 Next/Scratch。修复在
现有 CudaBlockRuntime 构造时，沿所属 stream 初始化三个 resident 槽的
全部字节；它不发布 residency，也不把未启用槽标记为有效数值阶段。
没有新增分配管理器、MPI 抽象层或修改数学公式、物理定义及数值门槛。

原生测试新增初始所有权快照检查：Current 的逻辑单元须与 Host 输入逐位
一致，分配填充及未启用槽须为确定的零，读取不能发布 residency。
修复候选使用新的源码和二进制身份重做受影响的存储、迁移、回滚、重网格、
重启及应用验证；原通过结果仅属于旧冻结候选，不能自动记到新程序名下。
新结果记录于 gpu-slot-initialization-1；学校使用 candidate-source-2 与
独立构建重新检测。检测缺陷修复验收完成前暂停候选发布。

2026-11-18 01:06 JST，学校作业 1025419 对修复后的 candidate-source-2
完成了 ARCH 本体的 level1 四工具检查。两个 rank 的 memcheck、initcheck、
synccheck 均为零错误，memcheck 同时零泄漏；racecheck 为零 hazard、
零错误、零 warning。每个工具运行均完成新增初始存储断言、11 次字段比较
和一次集体拒绝。已逐一核对 rank 日志、应用日志及两原生二进制哈希，
记录于 gpu-slot-initialization-1/school-level1-four-tools-verified-20261117T1606Z.json。
这关闭了原未初始化读取在该案例中的复现；更深层的 level3 基线、memcheck
及末端来源核验仍在同一学校作业中继续，不能将四工具 level1 结果外推到
所有层级或完整 AMR 应用。

修复版 GPU 服务器的 Release/Debug 原生 36 项矩阵正在重验。应用端的
Release、Debug 与 MPI OFF 三种构建已完成并独立冻结，嵌入源码清单及
编译配置均已核对；后续队列等待原生矩阵结束，再串行执行共享消费者、
30 个科学案例、54 组短程、六组兼容、五种错误重启及 512 步长程与逐位
续算。新构建报告为 gpu-slot-initialization-1/application-builds-2.json，
队列报告为 application-qualification-2.json。首次构建记录中遗漏了
已知原生测试文件的清单差异，相关失败保留；第二次按精确文件哈希核对
已知差异，未放宽来源核验或数值门槛。受影响验证完成前仍不发布候选。

2026-11-18 03:06 JST，修复版 Release 三维 36 项已全部通过并核验
540 个比较见证、36 个集体拒绝见证和初始所有权断言；Debug 及应用重验继续。
学校 level3 未插桩基线也通过（15 次比较、一次集体拒绝、64 个远端粗细面），
但作业 1025419 随后的完整 level3 memcheck 达到原定 5400 秒保护，
以 124 退出。两个 rank 日志没有最终检测总结，不能记为零错误通过。
失败后重新核验了 10,607 个源码输入和两原生二进制，身份未变。

已提交独立诊断作业 1026114：沿用同一二进制、完整案例、检测选项和
5400 秒保护，仅增加每 60 秒的 CPU/GPU 资源及应用进度采样，以区分
插桩开销、设备调度和等待。因复用 -march=native 二进制，仍经共享队列
分配原节点 spcc-a100g04；不重跑已通过的 level1 四工具或 level3 基线。
原失败报告保留，level3 memcheck 验收仍未完成。详见
gpu-slot-initialization-1/school-level3-diagnostic-8-20261117T1806Z.json。

11 月 18 日，修复版 Debug 的四 rank、RK2、37 物种、周期边界案例在第 2 个演化循环内申请显存失败。rank 1 报告 cudaMalloc 显存不足，其他 rank 拒绝准备并集体退出。CTest 在 1,624 秒后返回 8。失败时的显存占用没有采样记录。复验前已核对修复版通过的 36 项 Release、29 项 Debug、529 个源码输入及两个原生二进制。原案例使用相同程序、配置和时限重试，每 5 秒采样显存。其余 6 项随后串行执行。原始失败及本次复验分别见 gpu-slot-initialization-1/qualification.json 和 gpu-slot-initialization-1/native-resume-2/qualification.json。

11 月 18 日 13:32 JST，修复版完成单张 H100-20C 上的原生三维矩阵和存储回归。Release、Debug 各 36 项均通过。72 个布局逐项核验了 1,080 次字段比较、72 次集体拒绝和 72 次初始所有权检查，每个布局都包含跨 rank 的粗细网格交界面。核对的 529 个源码输入和两个原生二进制哈希均与修复版一致。

复验沿用了该修复版已通过的 65 项，并补齐 7 项。先前显存不足的四 rank 案例在原配置下用时 2,330 秒通过，复验期间采到的最高设备显存用量为 17,740 MiB。首次失败记录保留。逐例记录见 gpu-slot-initialization-1/native-resume-2/native-closure-verified-20261118T043328Z.json。共享消费者及应用回归已接续启动。

11 月 18 日，应用回归的前三组 CTest（22、22、6 项）及 Release 启动预检通过。Debug 启动预检误用了带完整调试符号的程序。13 个非法输入的双 rank 实际启动均触发 30 秒超时，原报告保存在 `gpu-slot-initialization-1/application-qualification-3.json`。用同一非法输入对照时，两个 rank 在第 28 秒仍在读取各自的 339,424,560 字节程序以核对身份。

按既有 Debug 发布方式分离符号后，224,153,424 字节的程序在 21.50 秒内返回了与查询一致的拒绝原因，输出目录未创建。已核对全部 14 个程序头、33 个装载区段、7 个调试区段及符号文件的 CRC。完整程序的超时记录保留。应用复验使用独立目录 `gpu-slot-initialization-1/application-resume-4`，沿用通过的四组记录，从 Debug 预检继续。

拆分符号的 Debug 应用已在 347.68 秒内通过 5 项启动预检。13 个非法输入均在各自 30 秒时限内返回与预检查询一致的拒绝原因，输出目录均未创建。用于预检的测试脚本和配置与学校冻结清单一致。详见 `gpu-slot-initialization-1/application-resume-4/preflight-recovery-verified.json`。

11 月 18 日，修复版完成全部 40 个共享回归命令组。Release 和 Debug 各通过 22 项 CTest，关闭 MPI 的构建通过 6 项。启动预检、固定网格、多维对照和异常启动检查均通过。30 个科学案例共完成 68 对 CPU/CUDA 检查点比较。逐案核对了测试输入、检查点哈希、结果与归档，30 份归档包含 1,878 个文件，各有最大成员恢复校验记录。验收明细见 `gpu-slot-initialization-1/application-resume-4/shared-verified-20261118.json`。54 组三维 MPI 短程实验已接续启动。

修复版在单张 H100-20C 上完成 54 组三维短程实验。组合覆盖 2 和 4 个 MPI 进程、三种积分器、三种空间重构和三种边界条件。378 次 CPU/GPU 检查点比较的最大缩放误差为 0，54 次同进程数重启续算的最终状态均与连续运行逐位一致。18 个周期边界案例的最大守恒漂移为 1.09 × 10⁻¹⁶。每个短程案例的检查点只记录到一种网格拓扑。逐案核对了 54 份归档及其分片清单，见 `gpu-slot-initialization-1/application-resume-4/short-matrix-verified-20261118.json`。

六组兼容性实验通过 24 次检查点比较和六次逐位续算。三维一级网格案例在当前缓存重新生成了一份 CPU 参考数据。两份缓存的程序身份、参数、字段布局和科学数组哈希均一致，分别核对了各自的原始归档。五种非法重启输入（缺失叶块、叶块越界、祖先重叠、所有权重复和进程数不符）均以预期原因退出，未写出 HDF5 科学数据。见 `gpu-slot-initialization-1/application-resume-4/compatibility-and-restart-verified-20261118.json`。512 步长程实验已接续启动。

### A5 修复版单 GPU 服务器验收（2026-11-18）

H100-20C 上的四进程三维 Sedov 周期边界案例完成了 512 步。每 32 步保存一次检查点，包含初始状态，共 17 个。第 192 步有 196 个叶块，第 224 步增至 364 个，随后保持到第 512 步。从第 256 步用相同的四个进程重启，最终字段与连续运行逐位一致。

从 189,530,130 字节的归档独立恢复了 311 个文件，共 6,803,350,557 字节，并逐文件核对 SHA-256。从恢复的检查点重新读取字段，与冻结的串行 CPU 参考逐次比较，17 次最大缩放误差均为 0，周期守恒量的最大绝对漂移为 4.174178364069192 × 10⁻¹⁷。17 组绘图输出各有四个已发布分片，数据均为有限值。临时恢复目录已释放，归档和清单保存在服务器。

| 修复版在 H100-20C 上的验证 | 结果 |
| --- | --- |
| 原生三维布局 | Release、Debug 各 36/36，共 1,080 次字段比较和 72 次集体拒绝检查 |
| CUDA 应用 | 54 个短程、6 个兼容性案例和 1 个长程案例，共 419 次检查点比较、61 次逐位续算 |
| 非法重启 | 5 种输入均按预期原因拒绝，未产生 HDF5 科学输出 |
| 共享回归 | 40 个命令组通过，其中 30 个科学案例完成 68 对 CPU/CUDA 检查点比较 |

收尾时再次核对了 529 个源码及生成输入，以及原生程序、应用、验证程序和 CPU 参考在内的 14 个二进制路径。旧候选的显存未初始化错误、Debug 超时以及本轮重试前的失败均保留在各自报告中。服务器证据根下的 `gpu-slot-initialization-1/application-resume-4/gpu-server-closure-20261118.json` 索引各阶段的报告与哈希，长程恢复及字段复核见同目录的 `long-verified-20261118.json`。

本次验收覆盖多个 MPI 进程共享单张 GPU、经主机暂存通信的 Cartesian Hydro。学校单张 A100 上，一级网格的四种 Compute Sanitizer 检测和三级网格的未插桩运行已通过。三级完整 memcheck 在 5,400 秒保护时限退出，尚缺两个进程的最终检测摘要。相同案例的诊断作业 `1026114` 于 11 月 18 日 23:45 JST 仍在等待调度。多 GPU、多节点及完整物理源项另行验收。

### A4 展开副本退役补充（2026-11-16）

上文 A3 退役时的“A4 未清理”只描述当时状态。随后为长程 MPI 证据腾出空间，
重新验证 A4 归档全部 39,034 个成员，并恢复最大候选 HDF5 核对哈希，才移除
19,294 个已归档的重复 HDF5 展开文件，逻辑大小 10,194,523,181 字节。
完整归档、原 manifest、配置、日志和冻结二进制保留；788 个位于 A4 根目录
之外的成员不在删除范围。原封存文件 source_files_retained 字段仍描述封存
当时状态，当前保留与恢复情况以外部收据补充：
/home/ubuntu/projects/ARCH-mpi-storage-20261113/retire-a4-hdf5。
