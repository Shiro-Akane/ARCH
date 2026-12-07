# CPU MPI 迁移失败、回滚与检查点续算

2026 年 12 月 3 日，三维周期边界 Sedov 案例在两种部署中完成验收：一台 CPU 运行两个 MPI rank，以及两台 CPU 各运行一个 rank。实验在第 4 步注入迁移失败，同一进程完成回滚和重试，写出标准 ARCH 分片检查点。新启动的两个 rank 从该检查点续算至第 12 步。两种部署的 12 份对应检查点逐位一致。[机读结果与原始验收报告 SHA-256](MPI-CPU-Migration-Restart-20261203.validation.json)

## 实际验证了什么

| 检查 | 观察结果 |
| --- | --- |
| 迁移与拒绝 | 叶块 `(level,x,y,z)=(0,4,0,0)` 从 rank 1 移至 rank 0。故障组在目标 rank 激活拓扑时拒绝此次迁移，两个 rank 均观察到拒绝。 |
| 回滚与重试 | 已接受的调度状态、物理时钟和三个数据槽保持一致。失败提案占用的编号保留，原进程重试时使用下一个编号。成功后两个 rank 的叶块数从 40/44 变为 41/43。 |
| 连续运行与重启 | 无故障和注入故障各跑至第 12 步，再分别从各自第 4 步检查点启动新进程。每种部署内部完成 14 次比较，两种部署之间完成 12 次比较。 |
| 科学状态与守恒 | 两个分片合计 42 个 HDF5 数据集和 56 个根属性，含 8 个物理场。比较覆盖数据类型、形状、场值、拓扑、归属、步数和物理时间。运行标识和配置标识允许随输出路径变化。最大绝对守恒漂移为 `1.3335686721571705e-17`，沿用原判据 `2e-11 + 2e-12 * max(abs(a), abs(b))`。 |

同一阶段还验证了三条 CPU 路径。第 32 步重启后发生重网格，叶块由 56 变为 84，第 36 至 64 步每隔四步的检查点均与连续运行逐位相同。缺少分片和分片内容等长损坏分别触发拒绝，恢复原分片后可续算至第 12 步。另一个案例读取双节点生成的第 8 步检查点，在单机两个 rank 上续算到第 12 步，终态相同。

单机和双节点的原生迁移测试各通过 9 个分组。双节点未拆分的整组在 300 秒保护时限退出，保留退出码 124。更早的试验还记录了带细化标志的叶块被拒绝、拆散同胞块后重网格被拒绝，以及实验断言错误地要求回滚已分配的提案编号。本次成功结果选用满足迁移条件的根叶块，并验证已接受状态恢复与编号单调递增。

发布时用下方的校验脚本重读了原始双节点数据，并分别用原实验程序和基于共享 MPI 分支重新构建的程序在单机重跑全部四组。两次单机复跑各通过 14 次检查点比较。双节点原始结果与这两次单机复跑的二进制身份分别列在机读结果中。

## 在 CPU 服务器复现

需要 Linux、支持项目构建的 C++ 工具链、Open MPI、ARCH 的 CPU 构建依赖，以及带 NumPy 和 h5py 的 Python 3。对双节点运行，两个节点须能以相同绝对路径访问仓库、可执行文件、解释器和实验输出。使用单独的服务器检出目录构建实验程序，ARCH 的可执行文件写在该检出的 `bin` 目录。

1. 准备测试专用构建。脚本从原生测试提取回滚检查，并只在生成的 Driver 副本中接入实验。它会核对生成源码的哈希。

```sh
repo=$(git rev-parse --show-toplevel)
case_dir="$repo/tests/integration/cpu_migration_restart"
runroot=/path/to/shared/new-cpu-run
mkdir -p "$runroot"
python3 "$case_dir/prepare.py" "$runroot/fixture"
cmake -S "$repo" -B "$runroot/build" -DCMAKE_BUILD_TYPE=Release \
  -DARCH_ENABLE_MPI=ON -DARCH_ENABLE_CUDA=OFF -DBUILD_TESTING=ON \
  -DCMAKE_PROJECT_INCLUDE="$runroot/fixture/overlay.cmake"
cmake --build "$runroot/build" --target ARCH
```

2. 在单机启动两个 rank，运行连续对照、故障重试及各自的重启续算。每次复现使用新的输出目录。

```sh
python3 "$case_dir/run.py" "$repo/bin/ARCH" "$runroot/single" -- \
  mpiexec -n 2 --host localhost:2 --bind-to none
python3 "$case_dir/verify.py" "$runroot/single" --placement single
```

3. 在已分配的两个 CPU 节点上各启动一个 rank。将 `NODE_A,NODE_B` 替换为实际节点名，保留站点要求的 MPI 传输参数。比较程序会核对每个 rank 的实际主机、分片哈希和各阶段证据。

```sh
python3 "$case_dir/run.py" "$repo/bin/ARCH" "$runroot/dual" -- \
  mpiexec -n 2 --host NODE_A,NODE_B --map-by ppr:1:node --bind-to none
python3 "$case_dir/verify.py" "$runroot/dual" --placement dual \
  --single-reference "$runroot/single"
```

原始双节点数据对应源码 `8867c838489bf49281e05fbfd183c721e0b99f1d`。机读结果分别列出生产程序和实验程序的哈希。跨部署比较要求两组数据来自同一实验二进制。故障模拟的是活着的 rank 集体拒绝一次迁移。rank 进程被杀死后的容错、改变 MPI 进程数续算以及多 GPU 运行均在本次验收范围之外。

主线同步后的曲线坐标支持范围和逐位对照见[双进程曲线坐标验收](MPI-CPU-Curvilinear-20261207.zh-CN.md)。
