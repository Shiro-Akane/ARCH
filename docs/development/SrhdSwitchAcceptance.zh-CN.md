# 第 7 步　燃烧与热传导的模型切换验收

对应[计划第 8.1 节](SrhdImplementationPlan.zh-CN.md)。[用户入口](../Reference.zh-CN.md#切换流体模型)给出正式参数。[CPU 验收](SrhdCpuAcceptance.zh-CN.md)登记前置资格，[热流方程](SrhdHeatConduction.zh-CN.md)给出特征、稳定条件和独立解，[构建对照](SrhdBuildAcceptance.zh-CN.md)单列编译与性能。

## 操作与支持范围

使用含两种模型的 ARCH 和 [BurnGradient 双用输入](../../simulation/BurnGradient/ModelSwitch.par)。从相同初态开始，唯一编辑为 `hydro_model = newtonian` 改成 `hydro_model = srhd`。两次运行分别使用空的输出目录。程序不替用户关闭已启用的输运通道。

- 本例为一维 Cartesian、单进程 CPU、周期边界、同步 AMR、HLL、MUSCL-MC、RK2、Helmholtz、aprox13、BE_NR 和 DenseLU。采用 541×201 的电子正电子表。[运行脚本](../../validation/srhd/switch_io.py)检查完整表摘要、算例源码、13 个物种的顺序和 EOS 身份。热流激活时必须是纵向运动。一般输入还需符合所选模型的算例和材料条件。
- `diff_integrator = RKL2` 保持原样。牛顿模型执行 RKL2。SRHD 由已解析计划选择与守恒量耦合的 `sr_heat_rk2`。该名称只读。示例预先给定 `sr_heat_relaxation_time = 2.5e-12`，单位为本征秒，仅用于验证。牛顿不把它纳入演化身份。原有文件缺少这个值时，SRHD 会说明缺项。启用引力、黏性或组分扩散的输入无法按本例直接切换。
- [共享材料系数](../../src/numerics/diffusion/MaterialCoefficients.h)沿用牛顿输运的材料计算。两种方程分别定义演化律。SRHD 的[主机热流池](../../src/driver/srhd/HeatPool.h)只在导热时分配，按 AMR 块号借用位置，三层本征热流与流体状态一起提交或回滚。每块的三个标量面共 384 字节，另有槽位索引、对齐及活跃格点与界面的临时工作区。牛顿的 Block 和设备存储没有增加这些成员。
- 牛顿沿用 v7 checkpoint。SRHD 使用 [v8](../../src/io/srhd/Checkpoint.cpp)，导热布局加上 `+Q-v1`，保存 `Q` 和单位。图文件的 `QHEAT` 为带符号的本征热流 \(cQ\)，单位 erg/cm²/s。`KAPPA` 为热导率，单位 erg/cm/s/K。换方程从初态开始，两个方向的跨模型续算均在创建输出目录前被拒绝。

## 实际运行

[CPU 检查](../../validation/srhd/switch.py)以 BOTH 运行牛顿、SRHD、再回到牛顿，比较输入原文和两种单模型程序。实际 CPU 预检与正式计划一致。243 和 244 项生效记录只有 `physics.hydro_model`、`diffusion` 和 `physics.diffusion.sr_heat_relaxation_time` 存在差异。终点为 10⁻¹⁰ s，分别比较同模型的状态，跨模型的步数和解允许不同。

| 实测项 | 牛顿 | SRHD |
|---|---:|---:|
| 宏步 | 59 | 66 |
| 热输运 | 118 个半步，236 个 RKL 阶段 | 132 个 RK 阶段，16 800 次格点更新 |
| 已接受反应子步 | 6 066 | 6 812 |
| 最大碳质量分数变化 | 1.38837×10⁻⁵ | 1.35599×10⁻⁵ |
| 终点最大 ENUC，erg/g/s | 9.6823×10²¹ | 9.7397×10²¹ |
| 最小、最大热导率，erg/cm/s/K | 2.05155×10¹⁶、3.03412×10¹⁹ | 2.05155×10¹⁶、3.03755×10¹⁹ |
| 最大界面热流绝对值，erg/cm²/s | 5.93762×10²⁹ | 5.16395×10²⁹ |
| ENUC 加密的活动块数 | 5 → 8 | 5 → 8 |
| 反应冻结且有温差时的峰值热流，erg/cm²/s | 4.93908×10²⁹ | 5.22146×10²⁹ |
| 再消去温差时的峰值热流 | 0 | 0 |
| 冻结、无加密、10⁻¹² s 单步，开关导热的最大温差 | 13 370.2 K | 6 170.5 K |

牛顿面上取本征材料公式给出的热导率和实际热通量，共采样 47 838 次。由[独立观察构建](../../validation/srhd/observe_newtonian.py)读取子步与界面量，单线程运行，在普通构建上逐位复核终点。生产内核不含新增计数。SRHD 记录格心系数、界面能量通量中显式的 \(cQ\) 项与 260 次粗细共面更新。表中两列的取样位置和输运方程不同。

- 沿用[牛顿耦合检查](../../validation/backend/verify_microphysics_coupling.py)的第一定律、质量和电荷审计，残差分别为 7.580×10⁻¹³、1.567×10⁻¹⁶、7.683×10⁻¹⁷。SRHD 对包含核质量和热流贡献的重子质量、动量及能量做周期积分，最大相对误差 7.86×10⁻¹⁷。两者均核对质量分数界限与归一。冻结对照保持 5 块且 ENUC 为零。
- 初版只按格心局部信号提议步长，在界面复查时频繁被拒绝。现在提议时使用全网格最大格心波速并预留 5% 余量。两阶段仍按局部面速和原 `diff_cfl = 0.8` 复查。此例最大联合 CFL 为 0.760564。完整运行零拒步、零修复、零缓存命中。
- 从 5×10⁻¹¹ s 的 checkpoint 开新进程。每个模型在单模型与双模型之间做四种写入与读取组合。8 组续算和回切牛顿的终点演化数据及网格逐位一致。文件身份、路径和进程记录单独核对。
- 在 [SNIaCoupled](../../simulation/SNIaCoupled/SNIaCoupled_2d_cartesian.par) 增加 SRHD 请求时，英文错误给出算例名、`gravity_type=self`、牛顿回退值和热弛豫时间提示。恢复原文后二维牛顿自引力运行至输入的 120 步上限，为 1.11181×10⁻⁹ s。目标时间 10⁻⁷ s 尚未达到。
- [Studio 实读](../../validation/srhd/studio.mjs)经 Host 和客户端审核三次运行的 9 帧。初始 SR 热流为零，后两帧包含正负热流，回切可读牛顿温度。错误单位、基底、平均方式、缺字段及关闭导热时的额外热流均被拒绝。该检查覆盖原生一维场与元数据，三维成像和实时追踪有各自的验收范围。

## 含 CUDA 的双模型程序

[设备切换检查](../../validation/srhd/switch_devices.py)在 RTX 3060 Ti 上以 CPU 和 CUDA 各运行一次牛顿模型。均为 59 步。牛顿 CUDA 的第一定律残差为 6.48×10⁻¹³。沿用[原有判据](../../tools/validate_cuda_amr_restart.py)比较密度、三分量动量、能量、ENUC、组分密度与质量分数。连续 CPU / CUDA 终点的最大字段归一差为 1.32×10⁻¹²。CPU → CUDA 与 CUDA → CPU 从半程启动，最大字段归一差分别为 1.02×10⁻¹² 和 1.45×10⁻¹²。同端新进程续算差为零。控制器与输出序号单独核对。

`auto` 为牛顿选择 CUDA，为 SRHD 选择 CPU 并报告原因。含 CUDA 的 BOTH 在 CPU 上运行 SRHD，结果与仅 SRHD 的 CPU 构建逐位相同。显式 SRHD CUDA 请求在输出前失败。本阶段没有启用 SRHD 设备求解器。

## 复现

从仓库根目录运行。Linux CPU 示例使用 GCC 12、Ninja、Release、严格浮点、测试开启和 KLU。先按[构建指南](../guides/Build.zh-CN.md)准备工具链、依赖、真实表和 Studio 的 Node 24 环境。Python 需要 NumPy、SciPy 与 h5py。为每次验收新建仓库外目录。按主机余量安排并行度，实际测试使用项目资源护栏。以下命令省去平台相关的工具链和依赖缓存选项。

```bash
set -eu
r=$(mktemp -d)
export OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1
s=validation/srhd
python -B "$s/observe_newtonian.py" "$r/observe"
for model in NEWTONIAN SRHD BOTH OBSERVED
do
    options=("-DARCH_HYDRO_MODELS=$model")
    if [ "$model" = OBSERVED ]; then
        options=(-DARCH_HYDRO_MODELS=NEWTONIAN "-DCMAKE_CXX_FLAGS=-iquote$r/observe")
    fi
    cmake -G Ninja -S . -B "$r/$model" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=ON -DARCH_ENABLE_CUDA=OFF -DARCH_ENABLE_KLU=ON "${options[@]}"
    cmake --build "$r/$model" --target ARCH --parallel 1
done
cmake --build "$r/NEWTONIAN" --target arch_cuda_single_level_validation --parallel 1
cmake --build "$r/SRHD" --parallel 1
ctest --test-dir "$r/SRHD" --output-on-failure
sr="$r/SRHD/bin/ARCH"
both="$r/BOTH/bin/ARCH"
python -B "$s/heat_math.py" "$r/SRHD/arch_srhd_heat"
python -B "$s/heat_reaction.py" "$r/SRHD/arch_srhd_stellar"
python -B "$s/heat_fronts.py" "$r/fronts" "$sr"
python -B "$s/heat_limit.py" "$r/limit" "$both"
for test in runtime amr stellar heat
do
    python -B "$s/$test.py" "$r/$test" "$sr" "$both"
done
python -B "$s/reaction.py" "$r/SRHD/arch_srhd_stellar"
python -B "$s/switch.py" "$r/switch" "$sr" "$both" "$r/NEWTONIAN/bin/ARCH" "$r/OBSERVED/bin/ARCH"
node "$s/studio.mjs" "$r/switch"
```

复验第 7 步的回退行为时，在支持 CUDA 的主机另建 BOTH 目录 `gpu`，配置 `-DARCH_ENABLE_CUDA=ON -DARCH_ENABLE_SRHD_CUDA=OFF -DBUILD_TESTING=ON`。这样保留牛顿 CUDA，SRHD 只在 CPU 上运行。双模型都启用设备求解器时按[第 8 步](SrhdCudaAcceptance.zh-CN.md#复验)传入第四个参数。

```bash
cmake --build "$gpu" --target ARCH arch_cuda_single_level_validation
python -B "$s/switch_devices.py" "$r/devices" "$gpu/bin/ARCH" "$sr"
```
