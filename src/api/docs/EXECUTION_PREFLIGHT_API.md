# 运行准备接口

`--check-run` 使用正式运行的配置解析、模型 `SetupChecked` 和后端选择，返回当前计算将使用的后端与线性求解器。它在独立进程中检查运行依赖，不构造 AMR 网格、不执行 `Init`、不推进时间，也不写入运行记录。配置编辑与 Preview 使用各自的接口，不调用本查询。

## 调用

从项目根目录提交原始 UTF-8 配置字节：

```sh
build/linux-core-with-cuda/bin/ARCH --check-run Sod --config-stdin --request-id run-001 < simulation/Sod/Sod.par
```

Windows 使用对应构建目录的 `ARCH.exe`。从 `cmd.exe` 调用前，先执行该目录的 `arch-env.cmd`，再使用同样的参数和输入重定向。相对数据路径以查询进程的工作目录为基准。

stdin 上限为 1 MiB；单个 JSON 响应上限为 8 MiB。正常完成返回 0，配置、后端或运行库检查失败返回 3。进程使用独立的 300 秒 CPU、360 秒 wall 限额；Windows 的 CPU 计量为 Job user time。此查询不施加 Preview 的地址空间／提交量上限，以便按需加载 GPU 运行库。资源耗尽或进程异常退出时可能没有完整 JSON，客户端应报告查询失败。

## 响应

外层字段为 `schemaVersion: "1.0"`、`kind: "execution-preflight"`、`version: "1"` 和 `status: "ok" | "error"`。

| 字段 | 含义 |
| --- | --- |
| `identity.caseId` | 本次查询的注册模型 |
| `identity.configRevision` | 原始输入字节的 SHA-256 |
| `identity.requestId` | 调用方提供的请求标识 |
| `data.hydroModel` | 与配置解析一致的流体方程标识。取 `newtonian` 或 `srhd`，旧版接口可能省略 |
| `data.requestedBackend` | 输入请求的 `cpu`、`cuda` 或 `auto` |
| `data.resolvedBackend` | 实际选定的 `cpu` 或 `cuda` |
| `data.linearSolver` | `none`、`denselu`、`sparseklu` 或 `cudss` |
| `data.diffusionIntegrator` | 生效的输运方法。取 `none`、`rkl1`、`rkl2` 或 SRHD 专用的 `sr_heat_rk2`。旧接口可省略 |
| `data.heatRelaxationSeconds` | 仅 `sr_heat_rk2` 提供。显式输入的正本征弛豫时间，单位秒。信号检查需要实际热力学状态，在初态验证时执行 |
| `data.fallbackReason` | Auto 选择 CPU 的原因；没有回退时为空字符串 |
| `diagnostics` | 带 `severity`、`code`、`message` 的诊断 |

失败响应的 `data` 为 `null`，包含至少一条 error 诊断。非法 UTF-8 标识返回空字符串；有效标识和已读取输入字节的 SHA-256 保留。`execution.meshConstruction` 和 `execution.timeStepping` 均为 `not_executed`。客户端应同时核验退出码、响应状态和完整输入身份。

## 后端选择与运行确认

已知内置算例因模型集合被裁掉时，`CASE_NOT_COMPILED` 给出补编方法。缺少注册且不在内置清单中的名称返回 `UNKNOWN_CASE`，可用 `--list-cases` 核对。内置算例只支持牛顿初态时，选择 SRHD 返回 `CASE_HYDRO_MODEL_CONFLICT`。即使同时缺少求解器，仍需先换用适配的算例或模型。`SrWave` 的牛顿对照需要 BOTH，以同时保留该初态和牛顿求解器。

配置错误保留 Core 的 `code`、`parameterKey` 和英文修复提示。超过 125 条输入错误时，最后附 `DIAGNOSTICS_TRUNCATED`。使用 `--inspect-config` 查看参数来源和具体位置。未知流体模型报告 `UNKNOWN_HYDRO_MODEL`。未编入的已知流体模型报告 `HYDRO_MODEL_NOT_COMPILED` 和构建选项。已编入的模型仍需通过组合预检。

查询和正式启动共用 Core 的能力检查与后端选择。正式启动只执行一次算例准备。算例、边界与执行预检通过后才创建输出和日志目录，此时尚未读取重启状态、初始化网格或推进时间。

当已选程序缺少编译能力时，错误诊断带有 `parameterKey` 和 `remediation`。后者的 `value` 为 `ON`。运行库或设备不可用时，诊断只提供排查建议，不包含编译选项对象。

| 错误代码 | `parameterKey` | `remediation.option` 或排查方向 |
| --- | --- | --- |
| `CUDA_NOT_BUILT` | `compute_backend` | `ARCH_ENABLE_CUDA` |
| `SRHD_CUDA_NOT_BUILT` | `compute_backend` | `ARCH_ENABLE_SRHD_CUDA`，同时要求 `ARCH_ENABLE_CUDA=ON` 和 `ARCH_HYDRO_MODELS=SRHD` 或 `BOTH`。完整命令见英文消息 |
| `KLU_NOT_BUILT` | `linear_solver` | `ARCH_ENABLE_KLU` |
| `CUDSS_NOT_BUILT` | `linear_solver` | `ARCH_ENABLE_CUDSS`，另需安装匹配的 cuDSS 并配置 `CUDSS_ROOT` |
| `CUDA_RUNTIME_UNAVAILABLE` | `cuda_device` | 驱动、可见设备与设备序号 |
| `CUDSS_RUNTIME_UNAVAILABLE` | `linear_solver` | 已配置的 cuDSS、cuBLAS 和 cuBLASLt 运行库 |

Studio 在 Run／Restart 的问题列表中显示建议。旧版 Core 可以省略两个附加字段。客户端不得执行诊断文本或自动发起构建。

普通 CUDA 流体计算和 DenseLU 不加载 cuDSS。需要 GPU 稀疏求解时才检查配置时选定的 cuDSS、cuBLAS 和 cuBLASLt 库。显式 CUDA 或显式 cuDSS 的请求不能在缺少能力时静默替换。后端及求解器均为 Auto、且 CPU KLU 路线可用时，可在网格构造前选择 CPU，并返回原因。

Windows 直接链接 cuDSS 的构建还依赖进程启动前的 DLL 检查；生成的 CLI 环境脚本和 Studio 启动环境负责这一检查。缺失 DLL 时，Core 本身可能无法进入本接口。

Studio 在准备 Run／Restart 时显示选定后端和回退原因；确认时重新查询，并检查已保存配置、程序与重启输入的身份。结果变化会要求重新准备。正式启动仍重复原有检查，随后执行网格分配、初始化和 checkpoint 兼容性检查。
