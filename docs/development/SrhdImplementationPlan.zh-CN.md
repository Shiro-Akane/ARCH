# ARCH 可切换流体模型的实施与验收计划

适用于 `physics/srhd` 分支。设计基线为 [main · 140a3843e · v1.4.4](https://github.com/Shiro-Akane/ARCH/commit/140a3843e4c4b961a61f44a36e15f482bd26ae1a)。代码链接固定到该基线。“现有”和“当前”均指基线。本文描述目标设计与放行条件，已发布功能和命令以 [构建指南](../guides/Build.zh-CN.md) 与 [参数参考](../Reference.zh-CN.md) 为准。

本计划覆盖单进程 CPU、CUDA 和 Studio。MPI 单独验收。遵循[实现所有权](ImplementationOwnership.md)、[配置契约](ConfigurationContractPlan.zh-CN.md)、[数值验收标准](CudaReleaseStandard.md)和[验证模块](../../validation/README.md)。

## 分支进度与验收入口

| 已完成范围 | 查阅位置 |
|---|---|
| 0–2.5　基线、构建选择、预检与调度 | [主线拆分记录](README.md)。主线单独接收了构建调度与预检改进。模型选择留在本分支 |
| 3　牛顿状态读写 | [内存布局、CPU 和 CUDA 对照](SrhdStateAcceptance.zh-CN.md) |
| 4–6　SRHD 单块、多块、AMR 和燃烧 | [方程、误差预算与实际范围](SrhdCpuAcceptance.zh-CN.md) |
| 7　纵向热传导与模型切换 | [热流方程及检验](SrhdHeatConduction.zh-CN.md)、[一行切换验收](SrhdSwitchAcceptance.zh-CN.md)、[构建与性能](SrhdBuildAcceptance.zh-CN.md) |
| 8　CUDA 与按需编译 | [CPU 与设备对照、内存、构建及实测](SrhdCudaAcceptance.zh-CN.md) |

本分支已验证单进程、一维 Cartesian 的 CPU 和 CUDA 组合。第 8 步的设备结论适用于该页登记的物理范围。第一次使用见[参数参考](../Reference.zh-CN.md#切换流体模型)。下面第 1–7 节说明设计取舍，保留基线调用关系。第 8 节是逐项放行条件。阶段编号与本文节号相互独立。

## 1　设计约束

1. **每次运行只选一种方程，每个状态槽只持有一份主量。** 保留现有 Block、AMR 树、Driver 调度和内存布局。方程拥有守恒量、原始量恢复、特征速度、通量、允许状态与源项写回。微物理接收局域物质状态。CPU 在运行或批次入口分派，CUDA 在 kernel 启动前分派。
2. **将编译集合与运行选择分开。** 新建构建目录默认只编牛顿，另有仅 SRHD、两者兼有。默认牛顿保留当前全部合法组合和用户扩展。双模型的新增成本由 SR 受支持的组合决定。编译能力表、解析词表和实际链接的入口各有用途。
3. **把“一行切换”写成可验证的用户行为。** 在同时包含两种方程的可执行文件中，同一份已适配算例从初态运行两次，仅修改 `hydro_model`。保留网格、初始物理量、EOS、组分、网络、燃烧、各输运开关及用户精度。两次都必须实际执行相应物理，输出可追溯。方程不同，数值结果可不同。跨方程读取 checkpoint、运行中换方程另行立项。

建议第一份联调样例取 **BurnGradient**。[Setup 与 Init](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/simulation/BurnGradient/BurnGradient.cpp#L53-L98) 要求一维 Cartesian、燃烧和网络，给出密度、温度、组分及零初速，没有强制自引力。现有 [ENUC 加密输入](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/amr/inputs/burn_enuc_amr.par) 和 [耦合验证脚本](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/backend/verify_microphysics_coupling.py#L1-L48) 已覆盖 Helmholtz、aprox13、三种 ODE × 两种 RKL、ENUC-AMR。保留原样例和六组牛顿对照，派生双模型专用输入，先开恒星热传导。再加有整体速度的独立算例，专门暴露固有时、动量和读错密度的问题。原样例本身尚不满足一行切换。

**两个反例决定兼容范围。** [SNIaCoupled](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/simulation/SNIaCoupled/SNIaCoupled_2d_cartesian.par#L15-L50) 指定 HLLC、自引力、核燃烧与 RKL2，[Setup](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/simulation/SNIaCoupled/SNIaCoupled.cpp#L71-L87) 要求自引力。应报告算例和引力冲突，保留其完整牛顿功能。[GaussianPulse](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/simulation/GaussianPulse/Gaussian.par#L71-L90) 可以用于独立输运验收。它的开关不能证明恒星物质也获得了相同非零输运系数。

## 2　主线调用关系与第一批拆分点

| 现有调用 | 当前约束 | 最小拆分 |
|---|---|---|
| [main](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/main.cpp#L60-L89) → Load → Create → [SetupChecked](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/interface/ProblemGenerator.cpp#L13-L26) → 边界、输出和 DispatchSolver | 当前完整预检晚于部分有副作用的准备工作。[配置解析](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/ConfigurationInput.h#L50-L86) 要求注册和声明，缺失注册现报 [UNKNOWN_CASE](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/ConfigurationInput.h#L118-L124) | 在词法解析后先判模型、已知算例和编译集合，能确定的冲突在创建输出前返回。继续保留 Setup 前后校验和来源核对。把正式运行与 check-run 共用的准备结果向后传，避免为复检重复执行有副作用的 Setup |
| [DispatchSolver](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/SolverDispatch.cpp#L182-L247) → ResolveEvolutionBoundaries → [ResolveExecutionPreflight](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/ExecutionPreflight.cpp#L31-L123) → read_chk 或 InitializeRootState → DispatchHydro | [初始化上下文](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/interface/ProblemGenerator.h#L35-L37) 目前只有 EOS。直到通量分派时才选择模型，已经错过初态和重启 | 初始化、重启、预览之前确定模型和状态版本。预览复用物理准备，允许机器缺演化设备时给出可信预览，并独立显示运行资格 |
| [DispatchHydro](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/bindings/DispatchHydro.cpp#L25-L85) → 积分函数指针 → EOS → Burn handle → 引力 → [launch_selected_run](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/bindings/DispatchImpl.h#L120-L145) | [run_simulation](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/Driver.h#L43-L50) 已将通量类型挡在外面，[IHydroSolver](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/integrator/IHydroSolver.h#L34-L78) 仅覆盖 patch 评价和更新 | 保留牛顿装配，外面用非模板运行入口按模型分一次。SR 在独立编译单元装配，不经牛顿引力工厂。公共时序接收已绑定的阶段操作 |
| [宏步](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/stages/DriverMacroStep.h#L181-L206) B½ → D½ → H → D½ → B½，[阶段调度](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/schedule/StageScheduler.h#L696-L715) 控制状态发布 | [重试入口](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/stages/DriverMacroStep.h#L52-L86) 当前受燃烧与宏步回滚开关控制，快速路径丢弃 execute 的布尔结果 | 给 SR 增加明确的接受、缩步重试、致命错误三个结果。首版允许明确终止。需要重试的方案必须先证明完整恢复。牛顿无重试快路径保持原行为 |
| [Driver 绑定](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/Driver.h#L69-L105) → 边界、温度、加密和输出 → [DriverIO](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/io/DriverIO.cpp#L47-L114) | 温度读取调用 recover，Γ₁ 用 ρcₛ²/p。部分检查在写文件前就发生 | 绑定由模型生成的场读取和合法性操作。Plot、Chk、GUI、AMR 使用同一字段定义，禁止各自推导速度或温度 |

### 2.1　配置与执行计划

[标准键](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/StandardParameterEntries.inc#L21-L41) 要求 solver、reconstruct、compute_backend、eos_type 等。[词法校验](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/InputResolution.h#L234-L253) 只接受现有通量和波速，`hll_wave_speed` 当前只有 roe / davis。[BasicExecutionPlan / ExecutionRequirements](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/policy/PolicyIds.h#L109-L150) 没有方程身份。建议按以下顺序解析。

1. `hydro_model = newtonian | srhd`，缺省恒为 newtonian，包括 SR-only 二进制。这样旧输入在 SR-only 上得到明确缺失能力提示，绝不悄悄换方程。`eos_type`、`solver`、`compute_backend` 保持独立。旧参数来源、重复键、未知键、条件必需和算例声明继续检查。
2. 给 [请求解析](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/PolicyDescriptor.h#L727-L753)、[计划具体化](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/PolicyDescriptor.h#L779-L815)、[需求提取](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/PolicyDescriptor.h#L844-L904) 贯穿同一 HydroModelId。计划另含状态格式、单位和能量约定、实际通量与波速、各模块闭合及版本。需求描述维度、几何、单块或多块、AMR、材料、边界和扩展场。只有一个模型值来源，禁止各层重读字符串。
3. 为双模型输入提供一次性配置方式。建议共用的数值键允许显式 `auto`，或保留通用牛顿值、加可选 SR 专用覆盖键。**首选显式覆盖**，例如共用 `solver=HLLC`、`hll_wave_speed=roe`，预先另填拟议的 `srhd_solver=hlle`、`srhd_wave_speed=relativistic_bounds` 和对应输运闭合。非活动组保留与词法检查，活动组做物理校验。两个组不允许覆盖燃烧、物种、输运开关或公差。Studio 展示生效值和来源。旧文件显式要求的不兼容方法应报告冲突并给出一次性迁移差异，避免自动篡改。配置语法只先实现一种。
4. [后端候选](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/capability/BackendCapabilities.h#L270-L314) 按相同物理要求分别求解。显式 CPU/CUDA 严格执行。[auto](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/capability/BackendCapabilities.h#L421-L467) 只允许同模型、同物理及精度契约的候选，保留原有可自动选线代的范围。预检记录决策原因，构造后不因数值失败改设备。预览支持、编译存在、可运行、科学验证范围分别展示。
5. 扩展 [生效配置身份](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/ConfigurationIdentity.cpp#L313-L359) 和 [字段清单](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/ConfigurationIdentityFields.inc)，同步 [Studio 清单](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/configurationIdentityFields.ts)。科学身份记录生效方程、物理和数值语义。编译身份记录编入的集合。完整输入保留未选分支的来源。单模型与 BOTH 的同方程结果应可对照，重启继续执行现有来源和兼容性约束。

### 2.2　建议的最小接口

- **运行准备**　同一份 PreparedRun 保存校验后的配置、材料、回调、需求、已解析计划和编译身份。绑定函数只在本进程使用，序列化时写稳定的语义 ID。禁止把函数地址、C++ 类型名或数组下标当作科学身份。
- **阶段绑定**　运行入口选择 Newtonian 或 SRHD 装配函数。每个函数交付初始化/重启校验、时间步归约、边界与 ghost、Hydro、burn、diff、AMR 转移、诊断/输出等必需批次入口。无须把这些操作塞进一个巨大的虚基类。优先沿用各模块现有接口。构造时检查每项请求都有实现和加载完毕的依赖。
- **状态增量**　现有 IHydroSolver::evaluate_patch 的导数缓冲是 vector<FluidVector>，物种约定是 ρX，还传入 IGravityPolicy。保留它作为牛顿实现接口。SR 批次自己持有 SrConserved 增量和 DX 缓冲，调度器只传块集合、槽、时间权重和完成令牌。先保留两种增量类型，待各自通过验证后再抽相同的 RK 线性组合。不能把 SR 增量强行塞入旧牛顿接口。
- **微物理提交**　按 half-step 或批次取受检只读点，物质内核产生组分增量、分项能量交换或输运系数。由各自的方程耦合器生成候选状态、回代并提交。调度层只处理是否接受、失败位置、步长建议及守恒统计，不能直接修改 eng。

## 3　State 的边界和 AMR 的真实消费者

### 3.1　存储、视图与生命周期

[FluidState](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/data/FluidState.h#L75-L98) 现有五个 SoA 主数组、诊断 ENUC、species-major 的 X、阶段修复记录和边界附件。[Host Block](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/storage/Block.h#L50-L56) 与 [CUDA 存储](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/runtime/control/CudaBackendInternal.h#L117-L154) 都有三个槽，设备另有可选备份。双份主量会让每个分配格点在每一侧额外承担 5 × 8 × 3 = 120 B，尚未计入回滚。建议以**默认牛顿新增常驻主数组为零**作为硬验收。

| 层 | 应做 | 保留或限制 |
|---|---|---|
| 分配和搬运 | 保留原 SoA、槽轮换和现有 [DeviceStateView](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/common/CudaCommon.cuh#L112-L144) 布局。增加内部受检构造器，为一个已绑定的运行生成只读或可写视图 | 先不全局改名。裸字段只供存储搬运和已审查的旧牛顿实现。新增公共算法通过类型访问，不允许两个 using 别名或强转冒充隔离 |
| 点状态与物质 | 牛顿保留 FluidVector 与现有 recover。SR 使用独立 SrConserved、SrPrimitive。共享 MaterialPoint 只交付静止系重子密度、温度、组分、EOS 和单位约定 | 禁止把 SR 守恒态传给 [现有 recover](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/state/StateAdmissibility.h#L100-L131)。该函数取 m/ρ 和 E−K，且有消减保护。错误配对必须编译失败，工厂的运行时模型错配在进入热循环前失败 |
| 瞬态缓存 | SR 按需缓存恢复结果和失败码。依赖块 UID、拓扑代、槽与字段版本、ghost 有效域、模型与 EOS 身份。首版允许无缓存作为对照 | 槽地址复用不能命中旧状态。burn、diff、reflux、重网格、恢复、跨侧写入都触发失效或版本更新。禁止复用拒绝步的温度 |
| 持久附加场 | 因果输运若引入热流、剪应力或扩散流，按需注册其位置、单位、约束、更新者和重启格式 | 必须覆盖槽、ghost、AMR、Host/Device 同步、回滚和 I/O，纳入 [资源估算](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/preview/InitialMesh.h#L43-L58)。绝不能拿 ENUC、可丢弃缓存或边界附件代放 |

建议 SR 理想流体先采用固定参考重子质量的 Valencia 平直时空形式。下式用 c=1 表示，W 为洛伦兹因子，h 含参考静质能。应用层保留 ARCH 物理单位，集中实现 c、动量与能量密度的换算，测试冷流和低速消减。

$$
D=\rho_b W,\qquad S_i=\rho_b h W^2v_i,\qquad
\tau=\rho_b h W^2-p-D,\qquad U_k=D X_k .
$$

不增加第二份 X。原有 X 作为存储，控制体更新与限制按 D X 组合，写回时检查和与上下界。恢复接口必须返回残差、迭代数、失败类别和修复量。解析理想气体可用[物理约束保持研究](https://arxiv.org/abs/1504.07707)中的允许域做前筛，接入有不同能量零点的表格 EOS 时重新论证，最终以该 EOS 的恢复和回代为准。后续 GRHD 可复用局部物质接口、恢复核心和局域坐标系 Riemann 求解。度规、体积密度化、lapse、shift、几何源项及时间依赖量单独提供。当前网格几何和牛顿引力不承担时空演化。

### 3.2　沿一次更新查漏

| 入口及证据 | 共享与拆分 | 应抓住的失败 |
|---|---|---|
| [真实初始化](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/problem/ProblemHelper.cpp#L190-L228) 和 [预览](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/preview/Preview.cpp#L248-L258) → [InitialStateConversion](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/problem/InitialStateConversion.h#L42-L78) | 一次重用用户的 Init 原始物理量。各模型执行 P2C、量纲和速度校验，再由各自 C2P 回读。保留压力或温度入口 | 同一点预览、实际初态、首帧输出不一致。超光速初态须指明位置、输入速度和单位 |
| [时间步](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/DriverUtils.h#L78-L96)、[HLL 组合](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/flux/FluxFunctions.h#L769-L781)、[格点更新](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/integrator/HydroCellUpdate.h#L118-L141) | 线性 HLL 组合可改成局部同类型泛型。物理通量、相对论左右波界、CFL、重构变量、守恒回代单列。首版用分段常量，再加 MUSCL 和允许域限制 | 仅替换 HLL 中间式仍用牛顿波速。侧向速度也参与 W 与特征速度。低维几何不能自动丢弃横向分量 |
| [物理边界](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/physics/boundary/PhysicalBoundaryHandler.h#L42-L50)、[层间 ghost](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/exchange/GhostExchange.h#L756-L834)、[粗细界面重构](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/reconstruction/AMRInterfaceReconstruction.h#L42-L81) | 保留邻接、索引、边界时刻、现有回调机制和界面专用限制器。抽离读写物理点、反射分量、可恢复性。仅运行时判断回调为空仍可能实例化牛顿转换 | 均匀单块通过，多块或首个粗细界面失败。逐项验证 periodic、outflow、reflecting 和用户边界，未审核组合精确拒绝 |
| [重网格准备](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/runtime/DriverRegrid.cpp#L378-L393) → [ExecuteMigration](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/topology/AmrTree.h#L932-L954) → Block → [状态检查](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/transfer/RegridTransferMath.h#L86-L94)、[限制](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/transfer/RegridTransferMath.h#L348-L395) | 保留 Host 拓扑、Morton、体积与已有曲线坐标角动量权重。模型提供延拓、守恒限制、组分权重和检查。SR 先限 Cartesian，必要时对子单元共同缩小斜率直至常值并重验父积分 | 逐子格截断破坏父平均。迁移失败不可发布新树，原 UID、数据和版本仍可用 |
| [Host 阶段](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/integrator/HostHydroIntegrator.h#L127-L152) → [接受检查](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/integrator/TimeIntegratorHelper.h#L191-L230)、[reflux](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/flux/FluxRegister.h#L649-L681)、[源项绑定](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/physics/gravity/HydroSourceBinding.h#L41-L61) | 保留寄存器拓扑、面方向及面积时间积分。即使关闭引力仍要注册守恒通量。SR 同步 D、S、τ、DX，热流及组分通量按模型登记 | 带符号校正可能把可行态推到域外。旋转后、校正后、发布前复查。失败时可一致重算两侧通量或回滚重试，禁止只夹粗格压力 |
| [指标](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/amr/refinement/RefinementIndicatorMath.h#L157-L184)、[选择](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/RefinementSelection.h#L94-L100) 与 [字段限制](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/RuntimeParams.h#L409-L410) | 保留阈值、组合和几何限定。区分静止密度与 D，温度/速度/ENUC 均标单位和参考系。仅开放验证过的字段 | 用 S/D 计算速度、把 W 梯度当密度梯度、静默忽略横向速度。未支持的横向输出或加密必须提示 |
| 设备 [交换](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/amr/CoarseFineExchangeKernels.cuh)、[迁移](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/amr/RegridMigration.cu)、[通量校正](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/amr/AmrFluxSurfaceKernels.cuh#L194-L224)、[指标](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/amr/RefinementIndicators.cu) | 与 Host 共用数学叶子，保留设备批处理和驻留。状态结果、修复预算和失败坐标经批量归约，避免逐格回主机 | CPU 通过不能替代 GPU 的同项验证。故障注入覆盖 kernel 完成、槽轮换、校正和迁移提交之间的窗口 |

**提交与重试。** 以 [元数据快照恢复](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/runtime/StateResidency.h#L508-L523) 和 [重网格事务](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/runtime/DriverRegrid.cpp#L429-L476) 为边界。验证数据与元数据一同恢复，包含旧 dt、建议步长、阶段时间、记录的面通量、修复预算、扩散日程、版本和完成令牌。分别测试关闭燃烧、只开燃烧、只开扩散和全开。失败步不能进入输出、加密判断或下一步缓存。回滚占用只在有需求的运行分配。

### 3.3　第 3 步的实现边界

[状态读写验收](SrhdStateAcceptance.zh-CN.md)记录牛顿 CPU / CUDA 的结构、编译、算例、性能和重启对照。

[主线独立合入记录](README.md#integration-history)对应 [#37](https://github.com/Shiro-Akane/ARCH/pull/37)。主线沿用原有牛顿目标、有效配置 v1 和 checkpoint v7。物理分支在父提交 `c605abae8` 上合入 `main` 的 `bbfbca546`，以本地合并点 `ace6b48a8` 为第 3 步的对照。分支保留第 2 步拆分后的目标、有效配置 v2 和第 2.5 步的单次任务池注册。往后合并时沿用这一关系，避免再次应用调度、诊断和目录创建顺序的补丁。

| 读写位置 | 当前约定 | 应保持的行为 |
|---|---|---|
| [Host](../../src/numerics/state/NewtonianState.h) 与 [CUDA](../../src/cuda/common/NewtonianDeviceState.cuh) | 先确认方程身份。在存在执行计划时比对配置与计划。每次操作用当前槽和含幽灵区、对齐区的完整步长构造视图 | 状态驻留、块句柄、拓扑代、槽轮换、回滚与同步仍由原拥有者管理。跨任何槽变更重新借用。无常驻点缓存 |
| [初态](../../src/core/problem/InitialStateConversion.h)、[预览](../../src/api/preview/Preview.cpp)、[物理边界](../../src/physics/boundary/PhysicalBoundary.h) | Init 回调返回后先检查组分长度，再交给缓存或 EOS。沿用牛顿能量构造、修复记账和原有边界拒绝条件。[物质点](../../src/data/MaterialPoint.h) 借用当前 EOS、连续 X，提供 CGS 的静止系密度和温度 | 预览保留用户给出的初始速度。边界保留原始内点与继承幽灵值、分阶段标量条件和交换后角点快照。CUDA 批量回调先验证槽所有者，重复目的单元保留最后一次写入 |
| [AMR 热力学](../../src/amr/refinement/RefinementThermodynamics.h)、[输出闭合](../../src/driver/io/NewtonianOutput.h)、[Plot](../../src/io/plot/PlotIO.cpp) | 按块读取现有状态，保留加密采样区域和各 EOS 原有逆解工作区。Plot 原生速度仍为储存动量除以密度 | 关闭的字段不额外求解。轴对称 VELZ、派生诊断与用户选择的组分照常输出。加密判据和守恒转移算法保持原定义 |
| [保存前检查](../../src/driver/io/DriverIO.cpp) 与 [重启](../../src/io/chk/ChkIO.cpp) | 已接受的 Current 物化后再检查守恒态、X、ENUC 与 EOS。牛顿 checkpoint 在创建目录或读取文件前确认模型身份 | 保留原生 X 与 ρX，沿用 v7。校验失败时保留原输出编号。其他模型不得借用牛顿文件入口 |

新增检查见 [Host 读写](../../tests/host/driver/test_state_access.cpp)、[设备类型](../../tests/cuda/runtime/test_cuda_compile_probe.cu) 和 [设备驻留](../../tests/cuda/runtime/test_cuda_store_lifecycle.cpp)。运行验收还需要独立构建、真实预览会话、双向 fresh restart、三槽和回滚、同后端数值逐位对照以及 CPU/CUDA 原标准。编译图一致只能排除新增生产编译任务。第 3 步继续使用直接访问存储的既有牛顿计算内核，不新增模型与 EOS、通量、网络的组合实例。SRHD 的守恒量、恢复和微物理写回仍按第 4–7 步分别交付。

## 4　燃烧和扩散如何真正保留

### 4.1　燃烧分三层

**第一层共享反应网络。** 保留反应率、物种编号、组分与能量常数、屏蔽、EOS 表、ODE 步进及线性求解设施。[BurnerHandle](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/burnsolver/BurnerHandle.h#L14-L55) 已把网络组合隔在一次调用之后。可以复用 handle 的组织方式。[核能约定](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/physics/network/NuclearEnergy.h#L1-L24) 和 [积分增量](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/burnsolver/coupling/odeFunction.h#L129-L150) 要区分结合能变化和非保守源。定温速率可复用不代表整套温度 RHS 与 Jacobian 可原封复用。

**第二层按模型定义热力学约束。** [当前热力学导数](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/burnsolver/coupling/BurnThermodynamics.h#L3-L14) 明确固定密度，[牛顿写回](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/stages/DriverBurnPolicy.h#L272-L339) 保留动能并加 ρΔe。保留这条路径。SR 首版建议固定参考重子质量，先统一 EOS 是否含电子静质量、核结合能零点和网络 Q 值的定义，逐项做能量清单。参考[包含核反应的相对论能量记账讨论](https://arxiv.org/abs/1802.05590)。具体方案需由 ARCH 的 EOS 表和网络实测确认。

- 选择把核质量差包含在总物质能量中的约定时，封闭均匀反应子步保持 D、S、τ，演化 DX 并重解温度、W 与 ρ_b。核结合能减少转成热能，禁止再向 τ 重复加 Q。若沿用剔除结合能的热能变量，另行推导一致的源项和焓，不能混用这两套约定。
- 微物理按固有时推进，平直时空沿流体世界线有 \(d t_{\rm proper}=dt/W\)。W 变化时在内部子步更新约束与时间换算。移动流一般不能同时冻结实验室守恒密度、静止密度和速度。逸出中微子等真实外源按四动量交换处理。重新验证温度导数、Jacobian、NSE 进入/退出、阈值与步长建议所用时间系。
- [Host 精确复用](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/stages/DriverBurn.h#L49-L92) 和 [CUDA 同态复用](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/runtime/burn/dense/CudaBackendBurnImpl.cuh#L112-L175) 保持牛顿原键。SR 首版关闭相关复用。待证明输入等价后才开放，键须覆盖影响 ODE 的守恒约束、组分、热状态、间隔、模型和能量约定。构造同 ρ_b/T/X 但不同速度的反例，分别对比开启和关闭复用。
- **验收**　静止与移动单区、反应冻结、正反反应平衡、受控外源、有限差分 Jacobian、子步收敛和拒步恢复。比较独立参考的组分与温度、重子数、能动量和 ENUC 的定义。先完成一种网络与一种 ODE 的全链，再逐个恢复 BD、ROS4、NSE、其他网络和自定义组合的资格。原有牛顿选项全部保留。

### 4.2　扩散要分清“开了”“有系数”“产生了通量”

[系数选择](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/diffusion/DiffFluxMath.h#L73-L118) 在恒星分支计算热传导率并给出 α。[系数初值](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/diffusion/DiffusionTypes.h#L54-L61) 中 D_spec 和 ν 为零。仅在脚本打开 species 或 viscous 并不能证明有物种混合或黏性耗散。[面通量](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/diffusion/DiffFluxMath.h#L198-L236)、[牛顿应力](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/diffusion/NewtonianViscousStress.h#L185-L222)、[RKL 阶段同步](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/numerics/diffusion/DiffusionAMRStages.h#L483-L535) 和 [CUDA 内核](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/diffusion/DiffusionKernels.cuh#L237-L286) 需要分别审查。

1. 共同保留材料系数函数、面邻接、几何尺度、边界选择与通量登记机制。牛顿 Fourier / Fick / 应力、RKL1/2 及现有稳定步长路径留在原处。
2. SR 首先交付热传导。先定参考系、热流相对于哪个物质流、能动量张量、弛豫时间、因果和稳定范围、初始热流及边界条件。若选粒子流定义速度的框架，须明确重子流与热流的关系。若选能量框架，需把导热和相应扩散流一致处理。可参照[相对论耗散流体综述](https://www.mdpi.com/1099-4300/26/3/189)。热流进入守恒量时，恢复和面通量一并改变。先论证分裂及时间积分的有效性，必要时采用独立的显隐式阶段。禁止给现有 RKL 改名后直接开放。
3. 组分扩散另验总重子流约束、分量上下界和携带焓。黏性另验应力约束、动量交换和耗散。若参数可由有依据的材料模型给出，写入生效配置与来源。缺必要的弛豫时间等物理量时，精确指明参数。不可虚构默认值以通过预检。
4. 记录每通道是否请求、是否装配、有效系数的范围、激活格点数、面通量范数与对守恒量的影响。均匀场零通量为正例。非均匀标定场另要求响应非零、方向正确、收敛且全域收支闭合。恒星热传导、非恒星非零组分扩散、剪切流分开验收。已有 [RKL 日程检查](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/backend/verify_microphysics_coupling.py#L237-L266) 只用于相应方法。

### 4.3　初态与输出是同一承诺的两端

- [PlotIO](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/plot/PlotIO.cpp#L176-L238) 当前由动量除密度导速度。建议 SR 明确 DENS 为静止重子密度，VEL 为物理三速度，新增 D、S、TAU、W 的明确字段及单位。ENER 和 ENUC 要声明参考能量、单位质量与时间系。旧字段维持牛顿含义。同步修订 [字段校验器](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/validation/io/verify_plotfile_fields.py#L213-L221)，保留原牛顿逐位检查，SR 用独立恢复与回代检查。
- [checkpoint v7](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/data/ProvenanceTypes.h#L26-L80)、[控制版本 4.0](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/config/ConfigValidation.h#L128-L140)、[兼容检查](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/chk/CheckpointCompatibility.cpp#L179-L208) 和 [装树前校验](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/chk/ChkIO.cpp#L144-L212) 形成一条链。建议保留目前合法的牛顿旧格式路径，SR 采用明确新版本并记录模型、布局、单位、能量约定、扩展场及耦合版本。模型不符在分配/发布新树前拒绝。相同形状、相同 γ 也不能通用。新版本缺身份不得猜成牛顿。
- [EOS 资产身份](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/hdf5/HDF5Writer.cpp#L258-L271) 单独管理。保留表 SHA、网络、边界、控制器、组合精度和有效设置。恢复后重建所有派生缓存。在 SR-only、BOTH 间做同模型 fresh-process restart，比较相同终点的整段与分段。另做 CPU↔CUDA 对照，采用各自验收预算。

## 5　模板与后端的边界

### 5.1　编译压力从哪里来

[类型表](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/PolicyDescriptor.h#L415-L434) 列出 4 种 EOS、5 种通量、PCM / MUSCL / PPM、4 种 MUSCL 限制器。[visit_policy](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/PolicyDescriptor.h#L555-L564) 对注册类型展开模板调用。[EOS 分派](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/physics/eos/eosdispatch.h#L148-L206) 和 [CPU 路径](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/dispatch/bindings/DispatchImpl.h#L77-L106) 叠加，在源代码层面形成 4 × 5 × (1 + 4 + 1) = **120 条候选组合**。这是估算编译展开面的依据，不等于有效物理组合、目标文件数或最终机器码数量。Euler/RK2/RK3 已在外层选择入口，不能再乘三。网络、ODE 与线代有独立分派，继续隔离。

| 位置 | 建议 |
|---|---|
| 保持现状 | 既有牛顿 EOS × 通量 × 重构访问器，原有 CPU 内联、OpenMP、积分函数指针、burn 批次复用、CUDA 访存与分族。保留牛顿已有合法组合，包括用户自定义边界、算例和网络。不要拿首批 SR 白名单反向过滤牛顿 |
| 适合局部模板 | 受约束的点态读写、P2C/C2P、左右物理通量与波速、重构变量、允许态检测、保守加权、热力学 RHS。仅在算法与运算顺序允许时共用泛型函数。CPU/GPU 共享数学实现，布局和遍历可分别优化 |
| 适合有限显式实例化 | 每个模型在自己的 .cpp/.cu 定义合法元组表和入口。第一批 SR 只生成 Ideal × HLLE × PCM，随后增加 MUSCL-MinMod、MUSCL-MC，共三个候选。按测量决定是否进一步拆文件或 extern template。没有物理差别的类型不额外乘一个模型模板参数 |
| 粗粒度分派 | 配置、Driver、宏步、AMR 树、任务调度、输出和 GUI 只持已解析身份或阶段函数。每个 block/批次进入一次专用循环。禁止在通量逐面、C2P 每次迭代或反应率内做模型 switch、std::function 或新增虚调用。现有 BurnerHandle 边界保留 |
| 首先不做 | 全局 Block<Model> / Tree<Model> / Driver<Model,EOS,Flux,Network,...>，模型宏改变公共类布局，复制一套调度与 HDF5，或把全部候选实例化后寄希望于链接器剔除 |

**CUDA 另有三个易遗漏的入口。**

- [通量分族描述](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/hydro/policies/HydroIntegratorPolicies.cuh#L50-L105) 可以描述缺失绑定，但 [实际 visitor](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/hydro/policies/HydroIntegratorPolicies.cuh#L149-L169) 先取 CudaFluxType 并断言属于 1 或 2。把 Host-only SR 标签加入现有通用列表，即使运行时永远不选它，也可能编译失败。保持原有两族，SR 使用专属允许列表或在取 traits 前编译期裁剪。
- [visit_eos](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/runtime/control/CudaBackendInternal.h#L65-L79) 和 [启动重载](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/stages/DriverStages.h#L480-L491) 涉及四种 EOS。把 SR 的具体调用放在已选 EOS 的窄入口中，避免由设备通用 variant 再生成所有不支持的实例。[后端接口](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/runtime/ComputeBackend.h#L435-L460) 与 [CUDA 实现](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/cuda/runtime/CudaBackend.h#L182-L209) 也要连同虚表检查。未编入方法可由无数学依赖的明确拒绝实现兜底，预检应先拦住调用。
- [四种 EOS 各两个 Hydro 对象](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/cuda/CudaBackend.cmake#L232-L266) 保持原归属。新增 SR 实例按测得的 NVCC 峰值决定分组。超大编译单元与大量小单元都要量化。共享的网络速率或 EOS 设施只编一次，SR-only 避免走完整牛顿燃烧、扩散和引力 kernel。

### 5.2　按需编译与分段扩容

保留 [Linux](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/README.zh-CN.md#L31-L35)、[Windows](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/README.zh-CN.md#L52-L57) 的简单三步流程。沿用 [现有平台与后端预设](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/CMakePresets.json#L65-L108)、[构建并行度](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/CMakePresets.json#L206-L265) 及 [依赖准备](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/dependencies/Prepare.cmake#L5-L22)。新增一个 CMake 缓存枚举 `ARCH_HYDRO_MODELS`，允许 NEWTONIAN、SRHD、BOTH。新目录缺省 NEWTONIAN。非法值配置期报错。已配置目录保留显式选择。不要把模型再乘进每个平台、桌面、CUDA preset 名称。

按[构建指南](../guides/Build.zh-CN.md#流体模型与分段编译)准备依赖，保留原有三步流程。仅 SRHD 使用 `cmake --preset linux-core -DARCH_HYDRO_MODELS=SRHD -DARCH_ENABLE_CUDA=OFF`。已有单模型目录可以重新配置为 BOTH，再构建 ARCH。需要暂停时可先完成 `arch_hydro_common`。每次改变选择都应核对实际链接和算例注册，见[分段构建验收](SrhdBuildAcceptance.zh-CN.md)。

仅 build 不能增加未配置的能力。切换平台或 CUDA 工具链使用对应的 Prepare 和 preset、独立目录。发布完整安装还要更新安装产物。扩容优先复用不变对象，允许重新生成注册、身份、受依赖影响的对象与最终 LTO 链接。记录实际重编清单。无需运行时加载插件。若要在不同时间分批预编重对象，可再开放模型对象目标，最终必须链接 ARCH 并复核二进制后才宣布可用。

### 5.3　要改到构建依赖闭包，才能称为 SR-only

| 主线依据 | 实施动作 |
|---|---|
| [递归收集算例与边界 SHA](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/Application.cmake#L28-L50)、[OBJECT 算例直接入主程序](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/Application.cmake#L255-L261)、[静态注册](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/core/problem/ProblemRegistry.h#L79-L106) | 已知内置算例用轻量元数据声明模型和必要文件。筛选时连带同目录物理及引力边界、SHA 和安装示例。元数据只描述，不二次 Register。保留用户通过 public include/ 接入、文件发现和原有静态注册。旧自定义算例默认保留牛顿资格，显式声明并验证后开放 SR。无法识别的外部算例不可假称已知可重编 |
| [源文件归属](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/Application.cmake#L52-L127)、[静态库依赖](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/Application.cmake#L192-L247) | arch_physics 当前 PUBLIC 链接 arch_gravity_cpu，arch_numerics 链接 arch_diffusion_math。移出模型专属依赖，将公共材料、场及数值工具和牛顿装配分开。审计 gravity/elliptic、driver 启动与扩散控制、边界模板、初始化/预览的传递引用。保留公共数据定义，不让 SR-only 链接牛顿求解器和引力实现 |
| [自定义网络发现](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/CustomNetworks.cmake#L5-L30) 与 [依赖设置](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/dependencies/Dependencies.cmake#L5-L21) | 一份已验证元数据派生 CPU/CUDA 能力与已选对象清单。保留 ID、用户包、CPU-only、稀疏/稠密、NSE 和资产校验。模型不能代替网络或线代开关。只有实际依赖允许时才裁工具库。OpenMP、严格浮点及 PCH 对应到新目标 |
| [资源与顺序](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/cuda/CudaBackend.cmake#L133-L166)、[对象链](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/cuda/CudaBackend.cmake#L283-L306)、[汇入库](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/cuda/CudaBackend.cmake#L384-L429)、[后续依赖](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/cuda/CudaBackend.cmake#L444-L486) | 用同一有效列表生成创建、重任务顺序、屏障、归档和链接。处理空集合和首节点变化，消除对 burn_ideal 等固定目标的隐式要求。保留 Ninja 重任务池和实际先后约束，包括生成网络、稀疏及链接阶段 |
| [IPO](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/BuildOptions.cmake#L29-L59)、[公共编译契约](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/Application.cmake#L133-L177)、[身份采集](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/BuildIdentity.cmake#L5-L37)、[缓存和目标属性](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/BuildIdentity.cmake#L115-L134) | 新目标进入身份清单，删除的目标不得再无条件读取。公共头的枚举值、布局、inline 实现和虚表跨模型集合一致。开关局限在构建目标和独立注册源。生成清单与有效编译选项纳入指纹。保留已受审查的源码身份范围 |
| [Host 测试](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/tests/HostTests.cmake#L225-L235)、[CUDA 测试](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/tests/CudaTests.cmake#L224-L238)、[PCH 与安装](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/Application.cmake#L322-L346)、[架构检查](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/tools/audit_architecture.py#L11-L82) | 同步更新测试依赖、安装与检查器，SR-only 要有可运行且已注册的示例。测试打开和关闭都能配置与链接。牛顿及 BOTH 不得借裁剪跳过原牛顿套件。SR-only 加回缺失能力负例和专属正例 |

**为何先按方程裁剪。** 这是用户直接需要的两个选择方向。第一版不增加面向最终用户的 EOS × 网络 × ODE × 重构细粒度裁剪矩阵。已有 KLU、CUDA、用户网络配置继续生效。等实测重型目标占比后再决定是否提供可选的微物理集合。SR-only 可以包含 SR 所需的 EOS、材料库、网络和共用算法，同时禁止任何仅服务牛顿演化的实例进入编译。

### 5.4　阶段 2.5　CUDA 分段并行构建

在改动 State 前，先用第 2 步的完整牛顿组合验证调度。第 0 步的 NVCC 累计用时来自分段续编，不能用作冷编译墙时。以同一源码、相同计算架构和优化选项下的串行冷编译重新建立对照。

1. **冻结输入。** 保存可复核的工作树清单、编译器、生成器、缓存选项、依赖来源、物理资产、预设和目标列表。保留所有已启用的 EOS、通量族、网络、ODE、边界、引力、输运与用户扩展。禁止用删除模板组合、启用快速数学、降低优化级别或关闭 IPO 换取时间。
2. **估算并行度。** 在配置阶段读取构建进程可用的处理器和内存，考虑 WSL、容器限额和系统余量。按实测单任务峰值区分大型网络、流体与普通对象。对资源信息缺失、内存偏小、单核和未知扩展保守处理。显示探测值、限额、生效任务数和选择理由。自动结果随重新配置更新，显式并行度在原构建目录中保留。
3. **落实到构建图。** 沿用 Ninja 的任务池和后端归档、Driver、应用间的完成屏障。核查不同池可能同时执行的任务总量，包括预编译头、测试、链接、生成网络和 Host 代码。安排内存占用互补的任务并行，限制大型编译的叠加。保留原来的简单配置与构建命令、手动池大小、全局并行上限和单任务回退。调度信息不得改变数值类型、运行注册表或设备代码生成参数。
4. **检查真实入口。** 覆盖预设、手工配置、Studio 构建入口、测试开关、原目录重新配置、单一目标、空构建和 CPU-only。测试模拟的可用资源、非法输入、手动覆盖和实际生成的 Ninja 图。其他生成器明确说明调度边界。面向用户的命令和调优建议归入[构建指南](../guides/Build.zh-CN.md)。
5. **本机实测。** 在独立空目录中串行安排各轮 Release 构建，关闭编译缓存，使用相同依赖和目标。单列配置、完整冷编译、最终链接与空构建墙时。记录进程组采样峰值 RSS、最低系统可用内存、交换增量、CPU 使用率和真实并行度。沿用[资源护栏](../../tools/run_memory_guarded.py)。保留中断记录，只有从空目录连续成功的运行可以计为冷编译。默认推荐应可在预留系统内存且无新增交换的前提下重复工作。
6. **验收。** 比对可达源与编译选项、归档成员及顺序、运行能力、算例和用户入口。对来自两种构建的程序交替预热与重复测量 Sedov 动态 AMR、独立燃烧、独立扩散和 BurnGradient 耦合。检查实际后端、物理终点、阶段、网格历史、字段、守恒和原有误差预算，报告中位数和离散度。复核持续性退化。构建失败、模块缺失或数值偏离不得作为加速结果。后续新增 SR 对象时重新标定，禁止未经验证直接沿用牛顿峰值。

## 6　让编译缺项对用户可操作

[现有命令表](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/ApplicationContract.h#L19-L33) 已有 `--config-schema`、`--inspect-config`、`--list-cases`、`--preview-capabilities` 和 `--check-run`。[check-run](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/inspection/ExecutionPreflight.cpp#L72-L100) 成功返回后端、线代和回退原因，异常统一为 RUN_PREFLIGHT_FAILED。建议保留统一 diagnostics 数组和严重级别，在新版契约上补结构化错误。构建时从模型描述生成“本产品识别的选项”和“当前实际链接的入口”。后者由二进制自报，[CMake 摘要](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/cmake/project/CapabilitySummary.cmake#L1-L15) 仅作为配置时提示。

下列片段来自本分支仅牛顿构建对 `BurnGradient` 的实际预检。错误以英文指出缺项和重编方式。`build` 是示例目录。使用预设时保持原工具链，改为相应目录。模型缺项与未实现的物理组合要分开处理。

```json
{
  "diagnostics": [
    {
      "code": "HYDRO_MODEL_NOT_COMPILED",
      "message": "This binary was built without SRHD. Reconfigure from the source root with cmake -S . -B build -DARCH_HYDRO_MODELS=BOTH and run cmake --build build --target ARCH. For SRHD alone use -DARCH_HYDRO_MODELS=SRHD -DARCH_ENABLE_CUDA=OFF.",
      "parameterKey": "hydro_model",
      "severity": "error"
    }
  ]
}
```

[模型策略](../../src/core/policy/HydroModel.h)区分未编入的 `HYDRO_MODEL_NOT_COMPILED` 和拼写错误 `UNKNOWN_HYDRO_MODEL`。本阶段的模型提示在消息中给出。未来若提供结构化重编操作，须由受信任的本地构建配置确定目录和参数。下表保留后续交互的设计条件。

| 用户遇到的情况 | 处理 |
|---|---|
| 键值拼错、未知算例或包 | 给允许值或注册提示。缺乏元数据时不推测源文件名或重编选项 |
| 已实现且当前未编入的模型、已知算例、后端 | 给具体缺项、已编集合、最少变更、扩容命令或选择已有二进制。区分 CPU 构建缺 CUDA 与有 CUDA 但设备不可用 |
| 未实现的方程或组合、牛顿引力冲突、未经验证的用户闭合 | 提示不支持的准确组合和已有范围。重编也无法解决时不显示重编按钮。避免把尚未实现的 GRHD 列成可配置选项 |
| 缺单位、EOS 数据、物理参数或回调 | 标注参数、条件、预期单位、资产或回调来源。缺表与缺编译能力分别处理 |
| 科学身份、状态版本或模型不符 | 指出冲突项。允许回到原二进制或原模型续算或从初态另起，不覆盖旧结果 |

**Studio 后续交互。** [参数面板](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/src/components/ParameterPanel/StandardCatalog.tsx#L38-L54) 让用户先选模型再看生效组合，保留未选的牛顿配置、自由文本和自定义参数。展示“可直接切换 / 需要重编 / 缺参数 / 当前不支持”，允许查看全部冲突和精确差异。[已有构建识别](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/existingBuildProfile.ts#L63-L85) 与 [本地构建配置](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/localBuildProfile.ts#L11-L22) 加入模型集合与身份。通过 [Configure](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/configureRunner.ts#L125-L133) → [Build](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/buildRunner.ts#L208-L215) → 新二进制能力探测 → [准备复验](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/runPreparation.ts#L160-L169) 更新状态。后端生成受控参数数组，GUI 显示操作并由用户触发，不执行诊断中的任意字符串。构建失败、旧进程仍在使用旧文件或二进制未更新时明确显示旧能力。切换模型、案例或构建使旧预览和预检失效。

## 7　Ray-tracing 可以跟初期工作并行

建议在“真实初态”和“Plotfile 跟踪”各放一个 **切片 / 射线体绘制** 切换器，复用同一相机、单位、色标、裁剪和点选组件。先给牛顿算例使用。渲染能力按浏览器或桌面环境检测，独立于 ARCH 编译了哪种流体、是否启用 CUDA。明确区分预览采样、演化叶格和屏幕显示精度。

### R1　真实初态

[三维采样](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/preview/Sampling.h#L23-L26) 默认 32³、每轴最多 64、总数最多 32768，[响应](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/Preview.h#L23-L30) 上限 8 MiB。[前端已有完整索引](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/src/data/RealInitPreviewProvider.ts#L61-L82)，[工作区](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/src/components/RealInitWorkspace.tsx#L302-L309) 可从体数据抽切片。先对三维 Cartesian 已声明标量做 WebGL2 射线投射，按 x1 最快上传归一化显示纹理，原 FP64 采样保留供核查。相机以物理坐标包围盒定比例，支持旋转、正交投影、截面裁剪、线性/对数、固定色标、最大强度投影和前向透明度累积。按物理步长修正透明度，参考 [GPU Gems 39](https://developer.nvidia.com/gpugems/gpugems/part-vi-beyond-triangles/chapter-39-volume-rendering-techniques)。

点选显示射线路径和选中深度，联动三向切片，明确最大值点、首个阈值点或手动深度。提示最小可辨尺度和削顶范围。[初始网格估算和场叠加](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/api/preview/InitialMesh.h#L43-L58) 与 Init 采样分别标注，均匀点采样不能标成实际 AMR 体平均。小热点可能漏采，应允许调整视窗或分辨率并显示预算。无 WebGL2 或资源不足时保留原切片和数值读数。1D、2D 不伪装成立体演化数据，轴对称旋转展示须另行标识和验证。

### R2　离线 Plotfile

[当前读取器](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/plotfileMetadata.ts#L543-L605) 有正式原生点读，overview 只接受 Cartesian 1D/2D 及受支持的轴对称数据。[文件和数据集限制](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/plotfileMetadata.ts#L32-L44) 为 64 MiB、单数据集一千万元素。[隔离进程响应](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/isolatedPlotfileMetadata.ts#L29-L38) 限制 64 KiB，[读取](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/isolatedPlotfileMetadata.ts#L63-L96) 还有单任务、超时和内存约束。32³ 个 float32 就有 128 KiB。逐射线点读会反复触发 [整文件校验](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/plotfileMetadata.ts#L607-L615)。

- 沿用 [项目文件选择](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/projectPlotfileMetadata.ts#L17-L39)、[请求边界](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/server.ts#L264-L272) 和 [取消机制](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/src/components/ProjectPlotfileAudit.tsx#L34-L60)。单设有界体读取通道，按字段、视窗、分辨率或分块返回二进制显示数据。明确独立的文件、内存、读字节、并发和延迟预算，旧元数据通道限额保持不变。大文件未通过新验证前提示限制，不能截取开头充当完整场。
- 使用 [原生几何](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/plot/PlotGridMetadata.h#L28-L60)、叶块范围和层级。第一版构造可控分辨率的体数据，明确采样或体积加权规则。高精度列积分用射线穿过各叶格的实际弦长，面上使用一致的半开区间规则，不重计父格和 ghost。禁止按文件块顺序拼接二维图。点选回查正式 FP64 原生点及层级，缩略视图不可作为守恒证据。
- 缓存按源文件身份、运行、序号、字段语义、数据版本和分辨率区分。显示时锁定帧间相机与色标，支持并排核对初态和首个已发布帧，时间不同必须显式标出。无所需字段时列出可选字段并提示未来运行的 `plt_variables`。

### R3　运行中跟踪

[RunControls](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/src/components/RunControls.tsx#L43-L55) 当前轮询受管进程。[Studio 任务 ID](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/studio/host/runController.ts#L246-L255) 和 [首次写图时生成的 plot_run_id](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/driver/io/DriverIO.cpp#L85-L97) 分开。[文件完成标记](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/hdf5/HDF5Writer.cpp#L546-L562) 先写，随后才 [checked close 和 rename](https://github.com/Shiro-Akane/ARCH/blob/140a3843e4c4b961a61f44a36e15f482bd26ae1a/src/io/hdf5/HDF5Writer.cpp#L691-L701)。建议发布成功后追加受管事件或原子更新小型清单，关联任务、plot_run_id、输出序号、物理时间、文件名和科学身份。原写出序号仍只在成功后推进。通知失败可重扫且不重写已发布数据。

跟踪只认指定运行的正式发布文件，校对路径归属、文件身份和结构。忽略临时文件、上次运行残留和过期响应。重启另分段，允许明确关联父运行。快速输出时取消过时读取，只保留最新可信帧，注明跳过的序号并允许暂停回看。目录扫描可发现候选，不能仅凭修改时间认领帧。未启用输出时给出 plt 频率设置提示。

### R4　物理射线追踪作为独立能力

上述三步回答“位置、方向、密度结构、激波和热点是否符合预期”。如需合成观测，先定义发射率、吸收率、频率、观测者、视线路径和光行时近似。SR 加入多普勒与像差，GR 再接度规、零测地线和辐射输运，可参考 [ipole](https://arxiv.org/abs/1712.03057)。普通透明度图不能标作观测亮度或引力透镜。可先交付有量纲的指定标量线积分，明确所积字段与参考系。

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

## 下一步的边界

下一项是第 9 步。分别验证 Linux 与 Windows 的 Core、Studio 预设。复核 NVCC 编译任务、模型切换和设备可用性，按第 7 节分别验收初态、离线读取与运行跟踪。界面呈现的能力必须来自选定程序。

多维 SRHD、曲线坐标、组分扩散、黏性、引力、GRHD 与物理辐射输运需要各自的物理定义与验收。
