# 三维笛卡尔 MPI 动态 AMR 审核记录

本次审核涵盖两个实验。数值运行基线为 `5b22c516a948c10664534a59102b2589e1e724c8`。在朋友的审核分支上，三维 CUDA 移植还保留了该分支已有的类型绑定和 CPU 曲线坐标支持。提交中的 `qualification.json` 记录实际测试的基线、构建和结果。

| 实验 | 实测范围 | 结果 |
| --- | --- | --- |
| H100 三维 CUDA 复验 | 单机单卡，2/4 rank × 最大细化层级 2/3，三维笛卡尔、周期边界、RK2 | 四组通过。原生程序覆盖动态重网格、迁移及集体拒绝。独立运行的 Sedov 应用覆盖检查点与逐位续算。三级的两个 rank 布局都从第 8 步续算至第 12 步。 |
| 同一次演化中注入迁移故障、回滚重试并写检查点 | CPU，单机双 rank，三维笛卡尔 Sedov，最大层级 3 | 主循环将网格从 84 个叶块、最大层级 1 推进至 196 个叶块、最大层级 3。在第 2 步迁移三级叶块 (24, 6, 6)，从 rank 1 发往 rank 0。故障组在发布所有权前失败，回滚后重试；两组分别写自己的检查点，再各自重启到第 12 步。32 次检查点对照全部逐位一致。 |
| 上述联合实验的 H100 运行 | 同一张 H100、双 rank | 在启动前暂停，GPU 留给 GNN。多 GPU 和跨节点 GPU 的验收也待完成。 |

### 检查了什么

故障组检查回滚后的所有权、handle、已接受步的元数据、内存池预留和可用量、时间及各存储槽。重试沿用同一叶块，随后将同胞叶块放在同一 rank，使生产重网格操作能够继续。两个连续运行在第 0、2、4、6、8、10、12 步比较，包括两个独立重启进程在内的其他五种配对分别比较第 4、6、8、10、12 步。既有验证器核对八个场、拓扑、所有权和分片，沿用项目已有的运行身份处理。CPU 最大守恒漂移为 `3.922643460052555e-16`。

### 如何复核

1. 在单独的测试检出中执行 `git apply tests/integration/mpi_3d_level3_review/driver-hooks.patch`，再按现有 MPI 配置重新构建 ARCH。补丁让初始细化停在一级，并在生产检查点之前调用随附的故障夹具，生产构建默认不启用它。
2. 以 `sedov.par` 为输入。创建 `control` 和 `fault` 两个工作目录，分别把输入中的 `out_dir` 指向该目录下的 `output`。设 `ARCH_LEVEL3_TRACE` 为对应工作目录的绝对路径，`ARCH_LEVEL3_ARM` 分别设为 `control` 和 `inject`。在两个目录里分别用 `OMP_NUM_THREADS=1 mpiexec -n 2 /path/to/ARCH Sedov run.par` 启动。CPU 记录采用 MPI ON、CUDA OFF；复现 CUDA 方案需要 MPI ON、CUDA ON，并设 `compute_backend = cuda`。
3. 在独立的 `resume-control`、`resume-fault` 目录中分别用两个新的 MPI 进程启动，将 `restart = true`、`restart_file` 指向对应原运行的第 2 步集合 `AMR_chk_0001.collection`，`out_dir` 指向各自的新输出目录，`ARCH_LEVEL3_ARM=resume`。两条路径均续算至第 12 步。
4. 四个目录就绪后运行 `python3 tests/integration/mpi_3d_level3_review/verify_checkpoints.py /path/to/four-runs <instrumented-binary-sha256>`。实际故障点及回滚断言在夹具内，检查点的独立读回使用项目现有 `cpu_migration_restart/verify.py`。原始检查点和归档保存在实验服务器上。
