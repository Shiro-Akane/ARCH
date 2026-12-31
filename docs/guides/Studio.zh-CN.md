# ARCH Studio

[English](Studio.md) · [构建与安装](Build.zh-CN.md) · [参数参考](../Reference.zh-CN.md)

Studio 可以编辑参数、预览初始状态、启动计算并查看 HDF5 输出。Core 是实际运行算例的 ARCH 程序，可以位于本机或集群。以下步骤适用于 Linux 和原生 Windows 11 桌面。[已测试的平台](../releases/PlatformSupport.zh-CN.md)

## 在集群上运行

**同一套桌面可以轮流连接多个 Core，每次打开一个目标。** 目标由站点、工程和已有构建共同确定。两个集群可以各有一个站点名；同一工程的 CPU 和 CUDA 构建也可以各有一个构建名。只在远端计算时，本机安装 Studio 桌面包和系统 OpenSSH 即可。[按用途选择构建方式](Build.zh-CN.md#studio-deployment)

1. 在启动页的 **Open an existing build over SSH** 中，按照站点部署时登记的名称填写 **Site**、**Project**、**Existing build**。例如同一工程可以登记为 `lab / demo / cpu` 和 `lab / demo / cuda`。名称由站点配置决定。
2. 第一次连接建议选 **Connect read-only**。状态栏显示所选站点；下方列出远端工程根目录、构建目录、执行物相对路径、SHA-256 和该程序实际包含的算例。把这些值与预期构建对照；需要核对具体二进制时，可在获准的远端节点进入所示工程根目录，运行 `sha256sum build/linux-core/bin/ARCH`，将示例路径换成界面所列的执行物。连接时 OpenSSH 校验入口主机密钥，Studio 另行核对远端账号、节点及已配置的作业分配号。[站点配置与身份检查](../../studio/desktop/README.md#inspect-an-existing-build-over-ssh)
3. 要编辑或运行，点 **Disconnect**，用同一组名称选 **Open remote workbench**。窗口显示 **Connected via SSH** 和站点名；展开 **Project / Remote Host → Executable → Fingerprint** 可再次核对 SHA-256，**Project details → Root** 显示工程根目录。打开远端工程内的 `.par`，保存后准备 Run，核对后端与输出目录再确认。
4. 要切换 Core，先保存希望保留的修改，点 **Disconnect** 回到选择页，再选另一站点或已有构建。连接意外中断后点 **Return to project chooser**。每次连接都会建立新会话。要观察原作业，重新选择原目标并打开 **Saved run history**。由批作业持有的计算在有效分配内可以继续；排队提交的作业也可在历史中查询或取消。

**在 GPU 分配上使用。** SSH 连接在代码层面支持站点已授予的 Linux GPU 节点。该节点上需要 CUDA 版 Core、兼容的驱动和所需运行库。需要验证 GPU 路径时，在远端保存的参数文件中设置 `compute_backend = cuda`。Run 准备页应同时显示 `Requested: cuda` 和 `Backend: CUDA`；显式请求在设备不可用时会被拒绝；若使用 `auto`，请查看实际选中的后端。计算启动后，可在 Run 日志和 `*_backend_plan.txt` 核对实际后端。初始预览使用 CPU。当前 Studio 的 Slurm 提交表只请求 CPU、内存和时限，GPU 资源须先按站点流程取得。XD2000 已完成单节点 CPU 的端到端实测；真实 GPU 集群运行及同节点 CLI 对照仍待验证。

## 打开项目

按[构建指南](Build.zh-CN.md)安装可选桌面组件。以下示例使用已启用 Studio 的 `linux-core`／`windows-core` 构建目录；若选择其他 profile，替换成实际目录。从项目根目录运行不带参数的命令，即可打开空白启动页：

Linux／WSL2：

```bash
build/linux-core/bin/arch-studio
```

Windows PowerShell；生成的启动器自动载入本机工具配置：

```powershell
& .\build\windows-core\bin\arch-studio.cmd
```

![Studio 空白启动页：选择项目、构建目录、程序、模型和参数文件](images/studio-start.png)

此时尚未打开项目，也未载入模型或 `.par`。点击 **Choose project…** 选择 ARCH 项目目录，再填写构建目录、Core 程序、模型和参数文件，点击 **Open project** 进入工作台。

### 指定模型与参数启动

也可以一次性传入项目、构建、模型和参数文件。以下命令使用已配置的 CPU 构建打开 Sedov：

Linux／WSL2：

```bash
build/linux-core/bin/arch-studio --project "$PWD" --build-dir build/linux-core \
  --binary build/linux-core/bin/ARCH --case Sedov \
  --source simulation/Sedov/Sedov.cpp --config simulation/Sedov/Sedov.par
```

Windows PowerShell：

```powershell
& .\build\windows-core\bin\arch-studio.cmd --project "$PWD" --build-dir build/windows-core `
  --binary build/windows-core/bin/ARCH.exe --case Sedov `
  --source simulation/Sedov/Sedov.cpp --config simulation/Sedov/Sedov.par
```

`--config` 把指定的 `.par` 载入 **Config** 工作区，供查看和编辑。上面命令中的选项含义如下：

| 选项 | 作用 |
| --- | --- |
| `--project` | ARCH 项目根目录 |
| `--build-dir` / `--binary` | 已有 CMake 构建目录及其中的 Core 可执行文件 |
| `--case` | 程序中已注册的模型，此处为 `Sedov` |
| `--source` | 绑定的模型源码，须与程序中的编译登记匹配 |
| `--config` | 启动时打开的参数文件，此处为 `simulation/Sedov/Sedov.par` |

文件与构建目录的相对路径以 `--project` 为基准，未指定时使用当前目录；参数文件须位于项目内。底部 **Configure** 执行 CMake 配置，**Build** 编译程序。

启动后，Config 显示 Sedov 模型及其参数。输入与构建就绪时会生成初始预览，也可点击 **Preview** 手动更新；选择 **Field → Pressure** 即可看到下图中的中心压力沉积区域。保存参数并确认 **Run** 后开始时间推进，再加载生成的 Plotfile，可查看后文展示的扩展密度场。

填写实际使用的构建目录与可执行文件；使用 CUDA 时选择对应的 CUDA 构建。便携桌面包在 Linux 下运行 `arch-studio`，在 Windows 下运行 `arch-studio-bin.exe`，启动页可填写相同的项目、构建、程序、模型和参数选项。保留整个包目录，科学计算 Core 及其运行库另行安装。Windows 便携包需选择可信的本机[工具配置](Build.zh-CN.md#windows-tool-configuration)。

<a id="workspaces"></a>
## 界面导航

![Config 工作区：Sedov 模型、参数文件、初始压力场与参数 Inspector](images/studio-config.png)

按从左到右的顺序查看界面：

1. 顶部 **MODEL / PARAMETERS** 显示模型与参数文件。展开 **Source & parameter association** 可查看路径。
2. 左侧 **Parameters** 是参数工作副本，**Config file** 用于打开或重新加载 `.par`。
3. 中间 **Real initial condition** 显示初始状态，右侧 **Inspector** 解释当前参数或采样点。
4. **Project / Local Host** 显示选定程序与构建；底部提供 Configure、Build、Preview、Run 和 Restart。
5. 右上角 **Workspace** 在 **Config** 与 **Plotfile** 之间切换。

图中使用项目自带的二维 Sedov 算例。中心亮点是初始压力沉积区域；时间推进后的爆炸波见后面的输出图。

## 选择模型与参数文件

在 **Real initial condition → Model** 选择已注册模型，再用 **Open Parameter File (.par)…** 或 **Load Project Parameter File** 加载参数。首次使用可选择 Sod 和 `simulation/Sod/Sod_beginner.par`。

模型列表来自选定的 Core 可执行文件。显式指定 Source，例如 `simulation/Sedov/Sedov.cpp`，会把项目绑定到该模型；更换源码时关闭并重新打开项目。添加自己的模型时，先按[算例指南](SimulationCase.zh-CN.md)注册输入并编译，再到 Studio 中选择。

## 查看与调整参数

![选中 Sedov 的能量沉积半径，左侧显示 Help，右侧显示参数 Inspector](images/studio-parameters.png)

通过参数分组或搜索框找到设置。**Help** 显示 `.par` 原始键、类型、单位和允许值；点击输入框后，右侧 **Parameter Inspector** 可对照 Working Copy、Saved value 和解析值。图中的 `deposit_radius = 0.03` 表示 0.03 cm。完整定义见[参数参考](../Reference.zh-CN.md)。

直接编辑文本框、选择选项或调整开关。继续操作前检查行内提示和 **View issues**。高级项和非活动项单独分组。ARCH 使用 CGS 单位，例如 cm、g/cm³、erg/cm³ 和 K。

- **Save** 更新已关联文件。
- **Save Working Copy As…** 在项目内保存新的 `.par`，并将它关联到工作台；适合保留原始输入的对照实验。
- **Download Copy…** 导出一个副本。用于实际运行的输入请通过项目保存动作关联。
- 文件被外部程序修改时，可重新加载磁盘版本，或将工作副本另存为新文件。

使用 GPU 时，在 Runtime 中选择 `compute_backend = cuda` 并保存，执行物需包含 CUDA。`cpu` 指定 CPU，`auto` 由 Run 准备选择受支持的路径。确认前核对请求后端、实际选择及原因，运行日志和 `*_backend_plan.txt` 记录实际路径。

## 预览与运行

### 配置模型与实际运行

打开本地构建目录，查看底部的 **Configured** 与 **Executable**。前者读取构建目录，后者来自当前程序。首次加入 SRHD 时，在 **Models for Configure** 选择 **Newtonian + SRHD**，依次点 **Configure** 和 **Build**。若只需 SRHD，可直接选 **SRHD**。CUDA 构建还有只给牛顿模型启用设备的双模型选项。保留现有设置可选 **Keep model settings**。站点管理的构建遵守该站点的配置权限。

![配置已选双模型，旧程序仍只含牛顿模型](images/studio-model-configured.png)

图中 **Configured** 已含双模型，**Executable** 仍只含牛顿模型。请点 **Build**，待程序更新后再选择 SRHD。

确认 **Executable** 显示所需模型后再预检。配置或构建失败时先看 **Terminal**，旧程序仍可能在磁盘上。编入 CUDA 也需要运行时有可用设备。单 SRHD 程序未指定算例时可从 **SrWave** 和 `simulation/SrWave/SrWave.par` 开始。

要同时保留燃烧和导热，使用 **BurnGradient** 与 [ModelSwitch.par](../../simulation/BurnGradient/ModelSwitch.par)，按[构建指南](Build.zh-CN.md)准备相同的物理表。双模型运行时只改 `hydro_model`，保存后分别从初态启动，使用隔离工作目录或先移出旧输出。已在运行的程序不随编辑变化。跨模型不能续读检查点。其他算例要逐项核对几何、材料、引力和输运通道的兼容性。

**Generate Real Preview / Update Preview** 使用当前工作副本计算模型初始状态，也可预览尚未保存的参数修改。选择 **Field**，再用 Fit、缩放或拖动查看。Plot presentation 调整坐标、配色和显示范围。**Initial AMR** 使用独立的块数与内存预算生成初始细化层级。Preview 采用 CPU 初始化；Run 开始时间推进。

修改 C++ 后使用 **Configure / Build**，让程序包含源码变化。构建面板显示进度与输入新鲜度。出现 `freshness-unknown` 时，打开诊断查看哪些依赖尚未核实。

![Run 准备界面，显示已保存参数、可执行文件和输出位置](images/studio-run.png)

保存输入后选择 **Run**，核对模型、程序、输出目录和拟执行命令，再确认启动。**Restart from checkpoint** 使用已保存的重启参数与选定 checkpoint。确认后的计算在独立终端运行，关闭 Studio 后也可继续；使用对应运行记录的 **Stop** 停止它。

### 查看三维初始场

在三维笛卡尔 **Real IC** 预览中选择密度、压力、温度、总能量密度或比内能，然后点击 **Show volume**。体视图使用 CPU 在均匀采样区间中心计算的 Init 点值。默认采样为 32³。调整 **Nx、Ny、Nz** 可重新采样，每轴 2–64 点，总数不超过 32,768。请核对面板中以 cm 显示的采样间距。缩放只放大现有样本，小热点仍可能漏采。**Initial AMR** 的叶块层级单独叠加在切片上。

拖动旋转正交视图。用 **Clip** 选择裁剪轴，**Keep** 指定从轴下端保留的比例。比较多次预览时可用 **Fixed range** 固定色标。**Log** 遮蔽非正值。**Maximum intensity** 投影每条射线上的最大可见值。**Opacity** 由近及远累积颜色，按射线穿过各采样区间的长度修正透明度。滑块指定色标顶端在最长边 1/32 长度上的不透明度。这些设置只控制显示，不模拟物理辐射转移或光线偏折。

点击图像选择射线，或在视图获得焦点时按回车选择中心射线。可选原始最大值、首个达到显示阈值的样本或手动深度。沿线剖面的距离从裁剪后的入射点算起。白线标出选定深度，手动选择时可以落在采样格内的任意位置。用 **Slice X/Y/Z** 查看所选样本所在的三个截面，Inspector 读取原始 FP64 点值。**Previous** 标识保留的上次预览。遇到 WebGL2 不可用或图形上下文丢失，可点 **Render on CPU**。界面分批绘制 288 × 192 图像，沿用同一相机、标量样本和点选射线路径。此选择只影响显示，计算后端不变。切片和原始读数仍可使用。点 **Retry WebGL2** 可重新检测图形支持。

## 读取 Plotfile

选择 **Workspace → Plotfile**，使用 **Project Plotfile Viewer · read-only**。

![已推进的 Sedov 密度输出，显示项目文件路径与元数据](images/studio-plotfile.png)

1. 在 **Project-relative file** 输入项目相对路径，例如 `output/sedov_standard/Sedov_HLLC_plt_0001.h5`，点击 **Read metadata**。选择实际运行产生的 `_plt_` 文件；`_chk_` 是重启检查点。
2. 核对物理时间、几何、维数与完成状态，再选择 **Stored field**，例如 `DENS` 或 `PRES`。
3. 要查看精确存储值，设置 **Block index、Start、Count**，点击 **Read raw samples**。采样行旁的 **Inspect** 显示单元坐标与单位。
4. 要看全域图像，点击 **Read global display LOD · scans leaves**。用 Fit 与缩放定位结构，叶块轮廓显示 AMR 网格。总览采用显示降采样，单元 Inspector 读取对应的原始存储值。

![Sedov 时间推进后的密度场与 AMR 叶块轮廓](images/studio-overview.png)

图中的二维总览采用 32 × 24 显示采样；叶块轮廓显示 280 块中的 128 块。

图像总览支持笛卡尔 1D／2D 和柱坐标 r-z 2D，其他受支持几何与维数可通过有界单元查询查看数据。下方 **Local file · legacy 1D inspection** 用于打开独立文件；需要完成状态与来源信息时使用项目查看器。

### 比较三维初态与演化帧

1. 在 **Show volume** 中选择标量，点 **Pin Init for Plotfile comparison**。本次窗口保留一份已核验的初态点采样。若准备比较首帧，请保存后更新预览，用完全相同的输入和程序启动计算。
2. 对带原生网格的三维 Cartesian 文件，点 **Read metadata**，选 **Scalar** 和 **Bins per axis**，再点 **Read 3D volume**。**Window** 给定各轴相对全域的范围。**Slice** 和 **Ray casting** 显示叶格与每个显示格相交体积加权的均值。检查小尺度结构时可缩小范围并重新读取。没有 WebGL2 时也可选 **Render on CPU** 或使用切片。
3. 全域、项目、算例、程序、输入字节、标量、单位和物理范围匹配时，勾选 **Compare with Init**。两侧共享视角和色标，各自标明时刻和采样方法。跨帧比较时启用 **Fixed range**。即使时间相同，点样本与叶格均值也可能不同。
4. 点选射线，再点 **Inspect raw point and column**。点值来自原生 FP64 单元，列积分沿选中裁剪段逐格累加存储值乘以弦长，单位为字段单位乘 cm。透明度是显示设置。读数不能直接解释为观测亮度或数值守恒证明。

![同一视角下的 Sedov 压力场，左图为初态点采样，右图为根据绘图文件计算的体积加权均值](images/studio-sedov-comparison.png)

两幅图的时间都是零。可先核对高压区的位置和范围，再跟踪后续帧。左上角的标签分别标出点采样和体积均值。

### 跟踪本次运行

在运行栏或 **Saved run history** 打开 **View Plotfiles**。选择 **Pause tracking** 检查已显示的帧，使用 **Publication** 回看，点 **Follow latest** 继续。关闭窗口或取消读取不会停止计算。每次重启独立记录。快速写图时会合并读取请求，界面标出跳过的序号。保留首条通知与最近 31 条，丢失通知可用 **Rescan outputs** 找候选，再点 **Verify file** 核验文件内的运行身份。扫描只检查本次运行的输出位置，达到上限会提示。旧程序发布的文件可从 **Workspace → Plotfile** 手动读取。

![跟踪一维 SRHD 运行发布的密度曲线与文件身份](images/studio-srhd-tracking.png)

先核对已显示的帧号、时间和模型。曲线给出显示格均值，点选后可检查原始单元值。

没有帧时，检查 `plt_dt` 或 `plt_dstep` 是否设为正值。缺字段时，下次运行前把对应标量加入 `plt_variables`。项目读取每个文件最多 64 MiB，三维体数据另限 8192 个叶块与 524288 个单元，显示分辨率最高 64³。超过预算时请减少写出字段或使用独立分析工具。

<a id="paths-on-linux-and-windows"></a>
## Linux 与 Windows 的路径

| 路径使用位置 | 填写方式 |
| --- | --- |
| 项目、编译器或程序位置 | 当前系统的原生路径：Linux 如 `/home/user/ARCH`，Windows 如 `C:/work/ARCH` |
| Studio 的 config、Plotfile 或 Save As 字段 | 使用 `/` 的项目相对路径，如 `simulation/Sod/Sod_beginner.par` |
| `.par` 中的输出、重启或表文件设置 | 相对计算工作目录的路径，或当前系统的绝对路径 |

Studio 从项目根目录运行 Core；CLI 使用终端当前目录。因此 `out_dir = output/first_sod` 相对该工作目录，**不是相对 `.par` 文件所在目录**。

将 Linux `.par` 移到 Windows 时，检查 `out_dir`、`restart_file` 和 EOS／网络表路径。`/mnt/c/work/ARCH` 属于 WSL，原生 Windows 使用 `C:/work/ARCH`。只替换分隔符不能完成路径转换；项目相对路径最便于共享输入。

参数文件使用 UTF-8，支持 LF 与 CRLF。路径值遵循 `.par` 语法，不照抄 shell 引号，也不依赖 shell 变量展开。命令行中的含空格参数需要引用。不同系统或编译器 ABI 使用各自的构建目录、CMake 缓存与依赖库。
