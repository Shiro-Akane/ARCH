# ARCH Studio

[English](Studio.md) · [构建与安装](Build.zh-CN.md) · [参数参考](../Reference.zh-CN.md)

准备好项目和编译出的 ARCH 程序后，就可以用 Studio 编辑参数、预览初始状态、启动计算，再查看输出的 HDF5 文件。以下步骤在 Linux 和原生 Windows 11 上使用同一套界面。已测试的配置与 Windows 平台限制见[平台说明](../releases/PlatformSupport.zh-CN.md)。

## 在集群上运行

Core 安装在集群时，本机只需要 Studio 桌面包和系统 OpenSSH。启动 Studio，在 SSH 区域填写站点配置里的站点、工程和已有构建名称。选择 **Connect read-only** 可先核对执行物散列和算例；需要修改参数或运行时，选择 **Open remote workbench**。参数文件路径相对于远端工程。

在工作台中保存输入，查看 Run 准备结果，核对执行物、后端和输出目录后再确认。站点配置决定是在已有分配里启动，还是提交到指定的 Slurm 队列。关闭桌面后，可重连并打开 **Saved run history** 查看原作业。排队作业可在这里手动刷新调度器状态或取消。[站点部署与权限设置](../../studio/desktop/README.md#enable-remote-operations)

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

**Generate Real Preview / Update Preview** 使用当前工作副本计算模型初始状态，也可预览尚未保存的参数修改。选择 **Field**，再用 Fit、缩放或拖动查看。Plot presentation 调整坐标、配色和显示范围。**Initial AMR** 使用独立的块数与内存预算生成初始细化层级。Preview 采用 CPU 初始化；Run 开始时间推进。

修改 C++ 后使用 **Configure / Build**，让程序包含源码变化。构建面板显示进度与输入新鲜度。出现 `freshness-unknown` 时，打开诊断查看哪些依赖尚未核实。

![Run 准备界面，显示已保存参数、可执行文件和输出位置](images/studio-run.png)

保存输入后选择 **Run**，核对模型、程序、输出目录和拟执行命令，再确认启动。**Restart from checkpoint** 使用已保存的重启参数与选定 checkpoint。确认后的计算在独立终端运行，关闭 Studio 后也可继续；使用对应运行记录的 **Stop** 停止它。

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
