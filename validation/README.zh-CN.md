# ARCH 验证与验收

[English](README.md) · [构建与测试选择](../docs/guides/Build.zh-CN.md) · [平台支持](../docs/releases/PlatformSupport.zh-CN.md)

核对计算结果时，先找到对应的物理问题。每节都给出可用的输入、参考解或参考数据，以及用来比较的物理量或误差。文中的实测值对应当时的源码、构建、计算后端和输入。v1.4.1 标签中保留了原始运行记录，包括未通过的检查。[按版本查看验证记录](https://github.com/Shiro-Akane/ARCH/tree/v1.4.1/validation)

## 运行检测

按构建指南启用测试。用 `ctest --test-dir build-cpu -N` 查看实际注册项，用 `ctest --test-dir build-cpu -R '^shared_stage_scheduler$' --output-on-failure` 运行指定检测。按本机构建替换目录。CPU/CUDA 应用对照使用同一次 CUDA 构建的 ARCH 与 checkpoint 比较器，各次运行使用独立的新输出目录。科学验证脚本使用 NumPy 和 h5py。[应用矩阵与运行参数](backend/README.md) · [数值验收标准](../docs/development/CudaReleaseStandard.md)

```sh
python3 tools/validate_backend_results.py --manifest validation/backend/cases.json \
  --arch build-cuda/bin/ARCH --checkpoint-validator build-cuda/arch_cuda_single_level_validation \
  --source-root . --build-dir build-cuda --output-root build/validation/backend
```

记录源码版本与工作树身份、二进制、工具链、后端、输入及物理表哈希、网格、物理时间或接受步数、参考解和误差定义。保留退出状态、修复次数、未覆盖范围及失败对照。各模块的 CSV 可直接核对代表性测量。标准参数文件的溯源注释对应 v1.4.1 标签中的原模块说明，运行输入保留原字节。[单个验证案例模板](CASE_TEMPLATE.zh-CN.md)

## 流体动力学

周期熵波在 $t=0.1$ 的精确平移有限体积均值用于检验 PCM、MUSCL 和 PPM 在 64、128、256 网格上的空间精度。256 网格 PPM 的 CPU、CUDA 密度 L1 误差均为 `9.73123e-10`。Sod 使用 Euler 精确 Riemann 解。平面 Sedov 在 $t=0.1$ 对照自相似解，要求密度和压力为正、激波位置误差至多三个网格，末两级 L1 收敛阶至少 0.5。守恒量和参考积分误差界为 `1e-10`。[输入](hydro/inputs) · [实测指标](hydro/metrics.csv) · [Sedov 参考](hydro/sedov_reference.py) · [独立时间积分参考](hydro/time_reference.py) · [Roe 通量参考](hydro/roe_reference.py)

## 狭义相对论流体

[横速激波的格平均检查](../docs/development/SrhdCpuAcceptance.zh-CN.md#含横向速度的精确波系)覆盖均匀网格、动态 AMR 和横向速度旋转。

[CPU 验收](../docs/development/SrhdCpuAcceptance.zh-CN.md)覆盖理想气体、守恒网格迁移和恒星燃烧。一维热传导的独立参考与门槛见[热流方程和验收](../docs/development/SrhdHeatConduction.zh-CN.md)。[模型切换检查](../docs/development/SrhdSwitchAcceptance.zh-CN.md)给出 BurnGradient、同模型重启和 Studio 实读验证步骤。[CUDA 验收](../docs/development/SrhdCudaAcceptance.zh-CN.md)覆盖 SRHD 的设备推进、恢复、网格迁移和 CPU 对照。双模型程序中，是否编入 SRHD 设备实现由 `ARCH_ENABLE_SRHD_CUDA` 单独控制。

用 Ninja 和 `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` 构建程序后，执行 `python validation/srhd/build_graph.py BUILD_DIR MODEL`。将 BUILD_DIR 替换为构建目录，MODEL 取 NEWTONIAN、SRHD 或 BOTH。需验证 SRHD 设备实现时追加 `--srhd-cuda`。

运行包请安装到新目录。在同一份源码中执行 `python validation/srhd/installed.py PREFIX MODEL`，核对表文件、许可证和安装示例，并用每个启用的模型实际推进。详见[构建与安装验收](../docs/development/SrhdIntegrationAcceptance.zh-CN.md)。

[Studio 测试](../studio/tests/README.md)包含续算和三维数据读取。[Studio 验收](../docs/development/SrhdStudioAcceptance.zh-CN.md)说明模型、后端、显示采样与文件原值的取证方式。

## 扩散

周期示踪组分的解析衰减解给出 $t=0.1$ 的组分扩散参考。RKL1、RKL2 输入均覆盖 64、128、256 网格。RKL2 在 256 网格的 CPU、CUDA L1 误差约为 `3.03238e-7`，末两级观测阶约 2.00005。两组均要求组分有界于 [0, 1]、L1 误差至多 `1e-5`、相对均值漂移至多 `1e-12`。RKL1 另要求 L∞ 误差至多 `1e-5`。RKL2 要求末两级 L1 收敛阶至少 1.8。CPU/CUDA 场对照的相对、绝对限差分别为 `5e-10`、`2e-12`。主机 `rkl_repair_weights` 检查阶段修复权重。设备构建注册的 `diffusion_rkl_parity` 检查设备执行。[输入](diffusion/inputs) · [实测指标](diffusion/metrics.csv) · [运行矩阵](backend/cases.json)

## 状态方程

在各表的有效区间内，以独立参考检验导数和反演，并记录表身份、坐标轴和闭合项。EOS 指标也保留未过线的原生 HShen 重构，例如该次采样有 32,514 处重构声速平方非正。已通过的归一化表及 Helmholtz 控制应按各自数据域解释。[EOS 指标](eos/metrics.csv) · [Helmholtz 参考](eos/helm_reference.py) · [表资源](../EOS_toolkit/README.zh-CN.md)

## 燃烧与反应网络

aprox13 单区燃烧以 BE-NR、BD、ROS4 比较独立能量收支与终态丰度。六个 CPU/CUDA 运行的丰度和残差最大为 `2.221e-16`。ODE 时间收敛和 NSE 平衡组成各有独立参考。24 步 Cellular 检查的 25 个 checkpoint 全部满足 ENUC 相对 `5e-9` 加绝对 `5e-12` 的限差。生成网络须保留各自物理终点及弱反应、平衡数据。弱网络宽容差对照误差 `3.3556e-6`，超过原定 `1e-7`。v1.4.1 的 audit31 稀疏求解实测中，memcheck 达到 `1e-10 s`，racecheck 观察到 `1e-12 s`。两次实测均采用场值误差界 `2e-10` 和限幅器误差界 `2e-8`。[该次实测的 sanitizer 配置](https://github.com/Shiro-Akane/ARCH/blob/v1.4.1/validation/backend/results/final-first-law-20260907/run_sanitizers.py) · [运行输入](burn/inputs) · [实测指标](burn/metrics.csv) · [第一定律验证](burn/replay_first_law.py) · [NSE 验证](burn/replay_nse.py) · [时间积分参考](burn/time_reference.py) · [弱反应参考](network/weak_reference.py) · [稀疏验证](network/run_sparse_validation.py) · [网络矩阵](network/runtime_cases.json)

## 自适应网格

按物理体积检查限制、延拓、回流校正前后的守恒量。三维 Cartesian replay 读取标准 Sedov 输入，在第 1、5、10、20、40、41、80 步观察八子块细化、粗化和再次细化。运行 `python3 validation/amr/replay_dynamic_3d.py --self-test` 检查负例，改用 `--build-dir build-cuda --output-dir build/validation/dynamic-3d` 可启动 CPU/CUDA 应用对照。柱坐标与球坐标须核对坐标图及壁面定义。曲线坐标应用矩阵对积分量要求相对/绝对限差 `2e-12`/`2e-11`，场值对照为 `1e-8`/`5e-12`。参考算子要求网格间距减半时标量误差及大于 `1e-10` 的黏性误差至少缩小 3.5 倍。历史旋转 AMR 三组后端对照均满足原定 `1e-12`。[Cartesian 矩阵](amr/gpu_cases.json) · [曲线坐标矩阵](amr/gpu_curvilinear_cases.json) · [几何参考](amr/geometry_reference.py) · [黏性收敛核查](../tests/math/geometry/ViscousGeometryCases.h) · [AMR 指标](amr/metrics.csv)

## 引力

均匀外加速度的解析速度为 $v=gt$。RK2、RK3 在 $t=0.1$ 的历史测量中，各场原定 L∞ 界限为 `1e-12`。密度与速度误差为零，能量最大误差 `4.44089e-16`。Jeans 生命周期涵盖三个维数与三种输出/细化方式，演化至 $t=0.02$，各从 $t=0.01$ 的 checkpoint 续算。冻结输入要求相对质量及总能量漂移不大于 `1e-12`、修复次数为零，并保留原 Poisson 残差目标。运行 `python3 validation/gravity/gravity_box.py --jeans-uniform-lifecycle --arch build-cpu/bin/ARCH --backend cpu --output build/validation/jeans-cpu`。[Jeans 输入](gravity/inputs/jens-short-contract.json) · [Jeans 场核查](gravity/check_jeans_plot.py) · [引力指标](gravity/metrics.csv) · [耦合矩阵](gravity/coupled_cases.json)

## 输入输出与续算

在独立进程达到同一物理终点时对照 checkpoint，核对场、拓扑、时间控制器、修复状态和续算步长。已记录的平滑平流第 25→50 步与 aprox13 BE-NR 第 10→20 步对照中，场差异为零，拓扑、属性和步长均无不一致。Plotfile 验证另行检查可视化读取的内容。[续算指标](restart/metrics.csv) · [续算程序](../tools/validate_cuda_amr_restart.py) · [Plotfile 契约](backend/plotfile_contract.py)

## 平台与版本验收

按所选构建的 CTest 清单区分 CPU 契约、须有真机 CUDA 的验收、特定提供方的测试。Host/Device 使用相同物理输入与原有限差。引用结果时注明 sanitizer 跳过、cuDSS 能力及坐标图、EOS、反应网络的适用范围。v1.4.1 发布说明记录 Linux 和 Windows 的 Run API、Studio、cuDSS 测试，真实 Sod 与 DenseLU 演化，以及大网络覆盖边界。SNIaCoupled 的联合验收保留重复 AMR 主案例失败及热过程覆盖空缺。热点功能终点仅覆盖相应的演化过程，点火机制需独立证据。[平台支持](../docs/releases/PlatformSupport.zh-CN.md) · [v1.4.1](../docs/releases/V1.4.1.zh-CN.md) · [CI 入口](../.github/workflows/README.md) · [低密度验收](low_density/README.md)
