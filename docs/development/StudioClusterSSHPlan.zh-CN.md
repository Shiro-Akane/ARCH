# Studio 集群 SSH 实施计划

**状态：功能分支实施计划，最终合并不包含本文。** 基线为 `docGUI/optimSSHverfi` 的 `0133d3723`。首个可交付结果是在本机 Studio 中选择**已获分配的 Linux 计算节点**上的工程和已有构建，运行一次短 CPU 算例，断开桌面后还能辨认并观察原作业。远端构建、GPU 和排队提交分别验收。

`main` 的历史交付记录将 SSH、集群和调度器列为延期需求。当时交付的队列服务于本机 Preview。现有 Studio 的工程文件、构建和进程管理均位于 Host；这使 SSH 可以接在桌面与 Host 之间，Core 继续接受现有 CLI 和 API 请求。[历史需求记录，第 23 行](https://github.com/Shiro-Akane/ARCH/blob/8b7080a63d234fbc3977fdf79b91632b7f4bca4e/studio/ORIGINAL_REQUIREMENT_CLOSURE_REPORT.md#L23) · [当前 Studio 结构](../../studio/README.md#source-layout)

## 首选实测站点 XD2000

XD2000 是本计划首选的真实集群。先在本地 SSH 环境验证连接、断线和错误处理，再用 XD2000 分配的计算资源运行一个短时的 CPU Sod 算例。站点的登录方式、允许的转发方式、软件启动位置、作业时限和配额，以实验当时的用户指南或管理员答复为准。

实测使用本人获准的账户和站点指定的入口。若远端 Host 或 SSH 转发需要额外许可，先向管理员说明程序用途、监听范围、预计时长及资源用量。编译和计算均在允许的节点及分配内进行。首次实测只启动一个短作业，按站点允许的频率查询状态。认证失败、策略拒绝或收到限流提示时，停止重试并核对原因；站点不开放的能力记为待验证。实验结束后关闭本次服务和连接，释放作业资源。验收记录写明实际获准和完成的项目；地址、账户和认证材料留在站点环境中。

## 从选择构建到启动计算

| 现有入口及行为 | 集群上的责任 |
| --- | --- |
| Electron Main 接受项目、构建目录和可执行文件选择，启动 Host，核对 ready 和 health，把 Renderer 的同源 HTTP 请求转给它。 | 桌面负责选择站点配置、SSH 认证、隧道、连接状态与本地窗口。远端工程通过受约束的工程名和工程内路径选择。远端路径由目标 Host 解释，不能交给本机文件选择器或 Windows/WSL 路径转换。[桌面启动与代理](../../studio/desktop/main.cjs) · [Host 引导](../../studio/host/desktop.ts) |
| `openDesktopProject` 调用 `existingBuildProfile`，检查 Ninja、Cache 中源码及构建目录、ARCH 目标和配置的二进制输出。随后 `openProject` 将选定 profile 交给 Build、Configure、配置检查、Preview 和 Run。 | 在目标机执行同一组检查。项目首次打开会生成新的 `projectId`；切换站点或重开 Host 后重新取快照。编译器、依赖、可执行文件身份和已编入的算例都以该机证据为准。[选择项目](../../studio/host/desktopProject.ts) · [已有构建](../../studio/host/existingBuildProfile.ts) · [Host 组装](../../studio/host/project.ts) |
| Renderer 持有 Working Copy。Host 保存时核对文件指纹；Preview 可用未保存文本，向所选 Core 查询能力并执行 Setup/Init。 | 编辑、图表和过期结果拒绝留在客户端。远端 Host 负责读写、并发保存冲突和短生命周期的 Core session；SSH 只传语义请求与有界结果。[文件操作](../../studio/host/config.ts) · [预览会话](../../studio/host/previewSession.ts) |
| `RunPreparationRunner.prepare` 读取已保存输入，检查注册、schema、资源路径、restart 模式和 `--check-run`；确认时 `consume` 再验输入、二进制、checkpoint、输出目录及后端选择。 | 两次检查与最终执行使用同一项目、文件系统和获分配的资源视图。桌面上的同名路径、GPU 或 Preview 成功状态均不能充当运行证据。[准备和确认](../../studio/host/runPreparation.ts) · [资源路径](../../studio/host/pathPreflight.ts) |
| `RunController.start` 冻结作业及输入，当前 Linux 入口依赖 `DISPLAY`、xterm、终端 PID 和限时回执。`executeRun` 认领作业、锁定输出、复验输入、启动 ARCH、写日志和原子状态。 | 需要替换的是把**已确认作业交给 worker**的方式。集群使用无图形交接，沿用同一 worker 和求解器参数。远端负责运行目录、停止和终态；桌面按运行身份查询状态与有界日志。当前活动进程核验依赖本机 boot ID 和进程启动时刻。[Run 控制器](../../studio/host/runController.ts) · [作业执行](../../studio/host/runWorker.ts) · [进程归属](../../studio/host/runSupervisor.ts) |

## 分阶段实施与验收

### 0　固定本地对照

以同一已有 Ninja 构建和一份 Sod 输入，记录选定二进制、保存输入、Run 准备、确认、输出及重启入口。保留 Linux/WSL 和原生 Windows 原有启动方式。

**验收**　现有项目选择、Run 准备、worker、停止与桌面关闭测试通过。记录可与后续对比的 CLI 终点及字段。错构建目录或输出程序被拒；只做预检没有演化输出。

### 1　连接与只读选构建，依赖 0

由 Electron Main 调用系统 SSH，使用用户配置的别名、主机密钥验证和现有认证方式。在获准节点通过固定入口接收结构化引导数据，核验站点、用户、节点或分配归属及协议版本，再启动匹配的 Linux Host；远端预置 Node 24+ 和该版本所需依赖。Host 仅监听远端回环；Main 代理仍服务本地同源接口。能力开放到项目、已有构建和算例的只读查询。

**验收**　先在可控 SSH 环境验证，再在一个实际分配中打开已有工程。故意使本地转发端口与远端监听端口不同，仍能核对 ready、health、协议和会话身份。协议不兼容、主机身份改变、转发受限、Cache 指向其他工程均给出可定位的失败，同名本地工程不能兜底。只读会话发出的保存、编译与运算请求在 Host 端被拒，重连后也不能沿用失效会话。

### 2　编辑、预览与运行准备，依赖 1

复用 Config、Preview 和 Run 准备接口。文件、表及 checkpoint 已位于远端工程或现有路径规则允许的位置。工作副本可预览，保存动作以远端文件指纹提交。远端注册表、能力和后端预检取自同一选定 Core。

**验收**　在远端修改文件后保存旧副本应报告冲突；未保存修改能做 Preview，不能据此确认 Run。更换二进制、替换 checkpoint、缺少表或设备须沿用相应的拒绝或显式回退规则。断线及切换项目后拒收旧 Preview；重启 Host 后重新握手并准备。

### 3　已有分配中的无终端 Run/Restart，依赖 2

只在现有交接点增加无图形方式。沿用确认、输入快照、worker 认领、输出锁和状态文件。将现有 `planId` 与 `runId` 的对应关系在交接前持久认领，重复确认或响应丢失时先查这份记录。远端回执用真实执行者身份表达，保留本地终端的 `terminalPid` 语义；交接不明时返回“结果未知”。在目标节点核实停止权限。

**验收**　在无 `DISPLAY` 的实际计算节点运行 CPU Sod。重复确认或丢失确认响应、断开 SSH、关闭桌面后，在分配仍有效时重连到同一作业，验证只有一份运行及输出。第二个作业占用同一输出应被拒；过期记录不能停止其他进程。分别验证正常完成、主动停止、分配失效以及从本次 checkpoint 启动新进程续算。同一执行物、输入和资源下，与直接 CLI 的终点和字段按项目既有标准比较。

### 4　远端编译与 GPU 资格，可在 1 后准备，完整验收依赖 3

有构建许可时，复用目标 Host 的 Configure、Build、manifest 和日志。并发由实际分配的 CPU、内存等限制决定；已有构建的 Run 流程可先交付。再以已有 CUDA 构建单独验证设备资格。

**验收**　实际 Ninja 增量构建、无变更重建、编译失败及新二进制切换均可辨认。中途断线时，仍在运行的原 Host 可报告当前构建；Host 重启后只认已持久化的 manifest，并将缺少终态证据的构建标明未知。CUDA 在已分配 GPU 上通过预检并实际完成短算例，与同机 CLI 核对；显式 CUDA 在无设备分配中被拒。无 GPU 或无编译权限的站点分别标记该项未验。

### 5　首个站点调度器，依赖 3

取得目标站点的调度器、提交规则和目录可见性后，只接一种。提交端负责申请、查询、取消和调度器作业号；计算节点在分配生效后复核环境和冻结输入，并调用同一 worker。把调度器作业号与项目运行记录关联。

**验收**　在实际队列观察排队、分配、启动、完成、排队取消及运行中取消。提交响应丢失时能对账；作业号、站点、所有者或节点不匹配时拒绝控制。排队超过现有本地交接等待时间仍可观察；待运行期间文件漂移、节点未挂载工程或调度器记录已过期时，状态有据可查。用同一短算例确认求解器执行结果。

## 实施时需要守住的三个边界

- **传输止于 Host。** 保留 Host 对实际监听地址、UI Origin、协议和桌面所有权的核验。Main 区分本地隧道端口与远端 Host 的 HTTP authority，私有握手信息只在受控通道中传递；对 Renderer 的健康状态响应去除私有字段。主机密钥、凭据和原始 SSH 参数由系统 SSH 与桌面侧管理，Renderer 只传站点和项目选择。站点若只提供登录节点，首期最多显示连接诊断，计算、设备探测和重型构建等待有效分配。[Host HTTP 边界](../../studio/host/server.ts) · [桌面桥接](../../studio/desktop/preload.cjs)
- **断线与结束是两件事。** 当前 Host 收到 stdin EOF 时关闭 Configure 与 Preview，等候活动 Build 排空。Build 的实时事件、Preview 的会话帧只对仍存活的原 Host 有效；重新启动后分别重读 manifest、重建 Preview 会话。Run 的记录可跨 Host 打开；活动状态必须由拥有该进程的节点或调度器证明。断线不能触发 Stop。本地十秒等待衡量终端交接，SSH 回包迟到和调度器排队应单独计时。恢复观察先核对站点、用户、分配及作业身份；同节点活动进程另核 boot ID 和启动时刻。共享文件系统上出现同名运行目录不足以授权另一节点按 PID 停止。[Host 关闭顺序](../../studio/host/desktop.ts) · [Build 状态](../../studio/host/buildRunner.ts) · [运行记录](../../studio/host/runController.ts)
- **资源和大文件属于执行站点。** 预检和 worker 都要保留站点授予的设备可见性、CPU/线程与必需运行库环境；当前 Linux worker 构造了很小的环境，须在第 3、4 阶段分别验证。输出锁和 checkpoint 身份在实际文件系统检查。首期要求工程及资产预先可见；Plotfile 使用已有远端只读查询，按需返回元数据、采样或切片。全目录同步、多节点 MPI 和第二种调度器各有独立需求，待有实际站点再决定。[输出预留](../../studio/host/runOutput.ts) · [Plotfile 查询](../../studio/host/projectPlotfileMetadata.ts) · [MPI 计划](MpiInfrastructurePlan.zh-CN.md)

第 2 阶段中的 Preview 可独立推进；第 3 阶段依赖已保存配置和 Run 准备通过。第 4 阶段的构建与 GPU 也可分别签收。一条有预编译 CPU 程序的路径即可先完成端到端 Run。每阶段只在职责发生变化的入口补测试。现有本地 Host/worker 用例继续覆盖共享逻辑；SSH 夹具只检验传输、身份、断线和进程交接。真实站点的验收记录保留执行版本、构建和输入身份、分配资源、终态及 CLI 对照，记录中省略账户、密钥和站点私有路径。规划时在上述基线以 Node 24.21.0 定向运行项目选择及 Run 准备、worker、supervisor、输出五个现有测试文件，39 项全部通过、零跳过。这是规划时的本地对照。本轮实现后的验收见下节。[Studio 测试入口](../../studio/tests/README.md) · [数值验收标准](CudaReleaseStandard.md)

## 阶段 0、1 验收记录（2026-12-03）

**阶段 0 已通过。** 在主工作树的 `733e07887` 选定已有 Ninja 目录 `build-cuda`，可执行文件为 `build-cuda/bin/ARCH`，SHA-256 为 `5cc3240e6983beb3ed3c6e8c048654732f7a03c7d65289269793fdab4470d566`。使用 `simulation/Sod/Sod_beginner.par` 的 CPU 设置，仅改为独立输出目录并启用末次 checkpoint（`chk_dt = 0.15`）。Studio 保存输入的 SHA-256 为 `87c31de1a205aaa8e4e9e1438175cc4b821efc0352ae2867d0dc9e4e1c812155`；CLI 在另一工作目录读取相同字节。

| 检查 | 实测结果 |
| --- | --- |
| 选构建、准备与确认 | Studio 通过现有项目选择入口打开构建。Run 准备通过后输出目录尚不存在；显式确认后由终端 worker 启动，退出码 0。复制的 Cache 与根目录不匹配、显式指定的程序与配置输出不匹配，均被拒绝。 |
| CLI 与 Studio 的 Sod | 两者均在第 104 步到达 `t=0.15`。对四份 Plotfile 和两份 checkpoint 逐数据集比较，154 组数组值相等，含 DENS、PRES、VELX、ENER。 |
| 从 checkpoint 续算 | 在新的保存输入中选定上述末次 checkpoint，设 `restart=true`、`tmax=0.16` 和独立输出目录。重新准备并确认 Restart，新 worker 在第 112 步到达 `t=0.16`，退出码 0。 |
| 回归范围 | Node 24.21.0 定向运行本地项目选择、桌面启动参数、Run 准备、worker、supervisor 和桌面关闭六个现有测试文件，44 项通过、零跳过。本轮复用了已有程序，无需重新编译物理库。 |

**阶段 1 的本地 SSH 验收已通过；XD2000 计算节点待验。** 在 WSL 内，以普通用户启动仅监听回环的临时 OpenSSH 服务。Electron 44.4.3 从启动器经 preload、Main 和系统 SSH 打开同一已有构建，实际列出 16 个已注册算例，其中含 Sod。只读入口复用 Host 的构建绑定、二进制检查和算例发现。部署设置、固定入口和断开后的操作见 [桌面维护说明](../../studio/desktop/README.md)。

| 检查 | 实测结果 |
| --- | --- |
| 握手与只读范围 | 末轮本地转发端口为 46097，远端 Host 监听端口为 64313；ready、私有 health、项目、构建和算例响应的会话身份一致，二进制散列与阶段 0 一致。Renderer 的 health 响应不含私有令牌。保存、编译、运行请求在远端 Host 返回 403。 |
| 错误归属与连接失败 | 错误节点、主机密钥改变、SSH 服务禁止转发和 Cache 归属错误均阻止打开工程。使用本地端口作为远端 HTTP authority 返回 403；不兼容的 SSH 引导版本在监听前被拒，不兼容的 HTTP 协议版本返回 426。 |
| 断线、重连和关闭 | 主动终止测试用远端 Host 后，实际桌面显示断线并清空算例和构建信息。旧连接不可用；重连生成新的项目 ID 和令牌，旧会话请求在 Main、旧令牌在 Host 均被拒。连接准备期间取消，SSH 子进程在会话发布前退出。显式断开后桌面正常关闭。 |
| XD2000 登录诊断 | 使用 VS Code 已有的 Windows OpenSSH 配置，严格校验主机密钥，登录成功。Slurm 查询本人运行中作业返回空列表；登录环境中未部署固定 Host 入口。待有分配、站点认可的转发方式及预置 Host 和构建后，在计算节点重做只读选构建。此次站点操作仅为登录和只读查询。现行[站点使用手册](https://www.cfca.nao.ac.jp/content/xd2000_manual)需通过 CfCA Web 账户查阅。 |

本轮定向回归共 66 项通过、零跳过，覆盖共享 Host HTTP 边界、SSH 引导、桌面启动与打包清单，以及阶段 0 的本地用例。Studio 类型检查、ESLint 和文档链接检查均通过。Windows OpenSSH 9.5p2 已核对启动选项并实际完成站点登录；桌面经 SSH 选构建的端到端验证环境为 WSL/Linux。

## 完成后的 v1.4.2 更新与合并验收

1. SSH 实施完成后，将实际交付的功能、适用的站点和分配方式、断线与停止语义、代表性实测和已知限制，整理成中英文 v1.4.2 更新说明。区分已验收与延期的阶段；例如只验证已有分配中的 CPU Run 时，不把远端 GPU、构建或调度器写为已支持。[中文更新说明](../releases/V1.4.2.zh-CN.md) · [English release notes](../releases/V1.4.2.md)
2. 最终合并只交付已验收的实现、测试与维护文档。本计划仅在功能分支用于实施和 review。提交合并候选前，将本文移出该候选的 Git 树，并清除对它的导航和链接。使用说明与更新说明应能独立阅读。
3. 以实际目标分支和最终候选提交核对 Git diff 和结果树，确认本计划路径无交付差异、候选树中查不到该文件。对该候选做干净检出，运行文档链接检查，并核对两种语言的 SSH 更新与相应实测范围一致，作为合并验收。
