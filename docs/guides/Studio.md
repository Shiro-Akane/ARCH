# ARCH Studio

[中文](Studio.zh-CN.md) · [Build and installation](Build.md) · [Parameter reference](../Reference.md)

Use Studio to edit parameters, preview initial conditions, run a calculation and inspect HDF5 output. Core is the ARCH executable that runs the case. It can be on your own computer or on a cluster. The steps below apply to Linux and native Windows 11 desktops. [Tested platforms](../releases/PlatformSupport.md)

## Run on a cluster

**One desktop can connect to several Core builds in turn. It opens one target at a time.** A site, a project and an existing build together identify the target. Two clusters can have different site names, and a single project can register separate CPU and CUDA builds. For remote computing, the client needs the Studio desktop package and system OpenSSH. [Choose what to build](Build.md#studio-deployment)

1. In **Open an existing build over SSH**, enter the **Site**, **Project** and **Existing build** names registered for your installation. For example, one project might offer `lab / demo / cpu` and `lab / demo / cuda`.
2. On a first visit, choose **Connect read-only**. The status shows the site. Below it are the remote project root, build directory, relative executable path, SHA-256 and cases compiled into that executable. Compare these with the intended build. To check the exact binary, open the displayed project root on the approved remote node and run `sha256sum build/linux-core/bin/ARCH`, substituting the executable path shown. OpenSSH verifies the entry host key. Studio also checks the remote account, node and any configured allocation ID. [Site configuration and identity checks](../../studio/desktop/README.md#inspect-an-existing-build-over-ssh)
3. To edit or run, select **Disconnect**, then choose **Open remote workbench** with the same three names. The window shows **Connected via SSH** and the site name. Under **Project / Remote Host → Executable → Fingerprint** you can check the SHA-256 again. **Project details → Root** shows the project directory. Open a remote project-relative `.par`, save it, prepare a Run and check the backend and output directory before confirming.
4. To change Core, save any edits you want to keep, select **Disconnect** to return to the chooser, then enter another site or build. After a connection loss, select **Return to project chooser**. Each connection opens a fresh session. To see the original job, reconnect to its target and open **Saved run history**. A batch-owned run can continue while its allocation is active. Queued submissions can also be inspected or cancelled from history.

**Using a GPU allocation.** The SSH code supports connecting to a Linux GPU node already allocated by the site. The node needs a CUDA-enabled Core, a compatible driver and the required runtime libraries. To check this path, save `compute_backend = cuda` in the remote parameter file. Run preparation should show both `Requested: cuda` and `Backend: CUDA`. An explicit request is rejected when the device is unavailable. If you choose `auto`, check which backend was selected. After the run starts, check its log and `*_backend_plan.txt` for the backend used. Initial Preview uses the CPU. Studio’s current Slurm submission requests CPUs, memory and wall time. Obtain GPU resources through the site’s allocation procedure first. The single-node CPU workflow has been tested end to end on XD2000. A real GPU-cluster run and a same-node CLI comparison are still pending.

## Open a project

Install the optional desktop using the [build guide](Build.md). These examples use the `linux-core` / `windows-core` tree with Studio enabled; substitute your actual build directory if different. From the project root, run the launcher without arguments to open the empty start page:

Linux / WSL2:

```bash
build/linux-core/bin/arch-studio
```

Windows PowerShell; the generated launcher loads its local tool configuration automatically:

```powershell
& .\build\windows-core\bin\arch-studio.cmd
```

![Empty Studio start page with project, build, executable, model and parameter selections](images/studio-start.png)

No project, model or `.par` is loaded yet. Click **Choose project…** to select an ARCH project, then enter the build directory, Core executable, model and parameter file. Click **Open project** to enter the workbench.

### Launch with a model and parameter file

You can also select the project, build, model and parameter file in one command. These examples open Sedov with a configured CPU build:

Linux / WSL2:

```bash
build/linux-core/bin/arch-studio --project "$PWD" --build-dir build/linux-core \
  --binary build/linux-core/bin/ARCH --case Sedov \
  --source simulation/Sedov/Sedov.cpp --config simulation/Sedov/Sedov.par
```

Windows PowerShell:

```powershell
& .\build\windows-core\bin\arch-studio.cmd --project "$PWD" --build-dir build/windows-core `
  --binary build/windows-core/bin/ARCH.exe --case Sedov `
  --source simulation/Sedov/Sedov.cpp --config simulation/Sedov/Sedov.par
```

`--config` loads the selected `.par` into the **Config** workspace for editing. The launch options above mean:

| Option | Purpose |
| --- | --- |
| `--project` | ARCH project root |
| `--build-dir` / `--binary` | Existing CMake build directory and its Core executable |
| `--case` | Model registered in that executable, here `Sedov` |
| `--source` | Model source to bind and check against the compiled registration |
| `--config` | Parameter file to open, here `simulation/Sedov/Sedov.par` |

Relative file and build paths resolve from `--project` (the current directory when omitted); the parameter file must be inside the project. The **Configure** button runs CMake configuration, and **Build** compiles the program.

On launch, Config shows the Sedov model and its parameters. When the input and build are ready, Studio generates the initial preview; **Preview** also updates it manually. Select **Field → Pressure** for the initial central spot shown below. Save and confirm **Run** to evolve the model, then open a generated Plotfile for the expanded density field shown later.

Use the build directory and executable you actually compiled. For CUDA, select that CUDA build instead. A portable desktop package starts with `arch-studio` on Linux or `arch-studio-bin.exe` on Windows; its project screen accepts the same project, build, binary, model and parameter selections. Keep the package directory intact. The scientific Core and its runtime libraries are installed separately. For a portable Windows package, select its trusted local [tool configuration](Build.md#windows-tool-configuration).

## Workspaces

![Config workspace with a Sedov model, parameter file, initial pressure field and parameter inspector](images/studio-config.png)

Read the window from left to right:

1. **MODEL / PARAMETERS** names the selected model and file. Expand **Source & parameter association** to check their paths.
2. The left **Parameters** panel contains the working copy. **Config file** opens or reloads a `.par`.
3. The center **Real initial condition** panel previews the model. The right **Inspector** explains the selected parameter or sample.
4. **Project / Local Host** shows the selected executable and build. The bottom bar provides Configure, Build, Preview, Run and Restart.
5. **Workspace**, at the upper right, switches between **Config** and **Plotfile**.

The illustrations use the supplied two-dimensional Sedov case. The small central spot above is its initial pressure deposition; the expanded blast wave appears in the output view below.

## Select a model and parameter file

Choose a registered model from **Real initial condition → Model**, then use **Open Parameter File (.par)…** or **Load Project Parameter File**. For a first run, use Sod and `simulation/Sod/Sod_beginner.par`.

The model list comes from the selected Core executable. An explicit Source selection, such as `simulation/Sedov/Sedov.cpp`, binds the project to that model. To select another source, close and reopen the project. To add your own model, follow the [case guide](SimulationCase.md), register its inputs and compile it before selecting it in Studio.

## Inspect and adjust parameters

![Sedov deposition radius selected, with parameter help and the Inspector visible](images/studio-parameters.png)

Use the parameter groups or search box to find a setting. **Help** shows its raw `.par` key, type, unit and allowed values. Focusing an input opens **Parameter Inspector**: compare the Working Copy, Saved value and parsed value there. In the illustration, `deposit_radius = 0.03` is a length in cm. Full definitions are in the [reference](../Reference.md).

Edit a text field, select an option or toggle a switch. Review inline errors and **View issues** before continuing. Advanced and inactive settings are grouped separately. ARCH uses CGS units, including cm, g/cm³, erg/cm³ and K.

- **Save** updates the associated file.
- **Save Working Copy As…** writes a new `.par` inside the project and associates it with the workbench. This is useful for experiments that should preserve the original input.
- **Download Copy…** exports a copy; use the project save actions for the input you intend to run.
- If the file changes outside Studio, reload the disk version or save the working copy under a new name.

For GPU execution, select `compute_backend = cuda` in Runtime and save, using a CUDA-enabled binary. `cpu` requests CPU execution; `auto` lets Run preparation select a supported route. Review the requested and selected backends and the selection reason before confirming. The Run log and `*_backend_plan.txt` record the route used.

## Preview and run

### Configure and check the executable

For a local build, compare **Configured** with **Executable** in the bottom bar. The first describes the build directory. The second comes from the selected executable. To add SRHD, choose **Newtonian + SRHD** under **Models for Configure**, then select **Configure** and **Build** in order. Choose **SRHD** to omit the Newtonian solver. A CUDA tree also offers both models with SRHD on CPU. Use **Keep model settings** to leave the existing selection intact. Site-managed builds retain the site's configuration permissions.

![After Configure the requested set contains both models, while the previous executable still offers Newtonian only](images/studio-model-configured.png)

Here **Configured** includes both models. **Executable** still shows Newtonian alone. Select **Build** and check the resulting program before trying SRHD.

Before preparing a run, check that **Executable** shows the model you need. If Configure or Build fails, check **Terminal**. The previous binary can still be on disk. A CUDA build also needs an available device at run time. An SRHD-only project can start with **SrWave** and `simulation/SrWave/SrWave.par` when no case was selected.

For burning and heat conduction together, select **BurnGradient** with [ModelSwitch.par](../../simulation/BurnGradient/ModelSwitch.par) and prepare the same material data as in the [build guide](Build.md). In a dual-model build, change only `hydro_model`, save and start each run from its initial state. Use isolated project roots or archive the old output first. Editing the file leaves a running calculation unchanged. Restarts require the original model. For other inputs, check geometry, material, gravity and transport compatibility.

**Generate Real Preview / Update Preview** evaluates the model's initial state using the current working copy, including unsaved parameter edits. Choose a **Field**, then use Fit, zoom or drag to inspect it. Plot presentation controls change axes, colors and display ranges. **Initial AMR** constructs an initial refinement hierarchy with its own block and memory limits. Preview uses CPU initialization; time evolution starts with Run.

After editing C++, use **Configure / Build** so that the executable includes the change. The build panel reports progress and input freshness. If it shows `freshness-unknown`, open its diagnostics to see which dependency could not be verified.

![Run preparation showing the saved configuration, executable and output selection](images/studio-run.png)

Save the input, choose **Run**, and review the model, executable, output directory and proposed command before confirming. **Restart from checkpoint** uses the saved restart settings and selected checkpoint. A confirmed calculation runs in an independent terminal and can continue after the desktop closes. Use the recorded run's **Stop** action to stop it.

### Inspect a 3D initial field

For a 3D Cartesian **Real IC** preview, select density, pressure, temperature, total energy density or specific internal energy, then click **Show volume**. The view uses uniform CPU Init samples at bin centres. The default grid has 32³ samples. Change **Nx**, **Ny** and **Nz** to resolve smaller features, keeping each axis within 2–64 and the total at or below 32,768. Check the displayed spacing in cm. Zoom enlarges the existing samples, so a small hot spot can still be missed. **Initial AMR** shows the separate leaf hierarchy on slices.

Drag to rotate the orthographic view. **Clip** selects an axis and **Keep** retains the indicated fraction from its lower end. Use **Fixed range** to compare previews on the same scale. **Log** masks nonpositive values. **Maximum intensity** projects the largest visible sample on each ray. **Opacity** blends samples from near to far using the path length through each bin. At full scale the slider specifies opacity over 1/32 of the longest side. These are display settings only. They do not model emission, absorption or light propagation.

Click the image or press Enter with the view focused to inspect the central ray. Choose the raw maximum, first sample reaching the display threshold or a manual depth. The trace reports distances from the clipped entry point. The white line marks the selected depth. A manual depth can lie anywhere within a bin. **Slice X/Y/Z** opens the chosen sample's plane and the Inspector reads its original FP64 value. **Previous** marks a retained preview. If WebGL2 is unavailable or the graphics context is lost, choose **Render on CPU**. It draws a 288 × 192 image in short batches using the same camera, scalar bins and ray paths as the inspector. This changes only the display. Slices and raw numerical readouts remain available. **Retry WebGL2** checks graphics support again.

## Load a Plotfile

Choose **Workspace → Plotfile** and use **Project Plotfile Viewer · read-only**.

![Project Plotfile controls and metadata for an evolved Sedov density output](images/studio-plotfile.png)

1. Enter a **Project-relative file**, such as `output/sedov_standard/Sedov_HLLC_plt_0001.h5`, and click **Read metadata**. Use an actual `_plt_` output from your run; `_chk_` files are restart checkpoints.
2. Check the physical time, geometry, dimensions and completion status. Select **Stored field**, for example `DENS` or `PRES`.
3. For exact stored values, choose **Block index**, **Start** and **Count**, then **Read raw samples**. Use **Inspect** beside a sample to see its coordinates and units.
4. For a full-domain image, choose **Read global display LOD · scans leaves**. Fit and zoom locate features; leaf outlines show AMR blocks. The overview uses display downsampling. The cell Inspector reads the corresponding stored cell.

![Sedov density field after time evolution, with AMR leaf outlines](images/studio-overview.png)

This two-dimensional overview uses a 32 × 24 display grid. The outline overlay shows 128 of the 280 leaf blocks.

Image overviews support Cartesian 1D/2D and cylindrical r-z 2D. Other supported geometries and dimensions offer bounded cell queries. The lower **Local file · legacy 1D inspection** opens a standalone file; use the project viewer for completion and provenance information.

### Compare initial samples and a 3D publication

1. Under **Show volume**, select a scalar and click **Pin Init for Plotfile comparison**. The window retains one verified initial sample. To compare the first frame, save and refresh the preview, then run the same executable with identical input bytes.
2. For a Cartesian 3D file with native geometry, click **Read metadata**, choose **Scalar** and **Bins per axis**, then **Read 3D volume**. **Window** uses fractions of each domain axis. **Slice** and **Ray casting** show means weighted by the volume of intersection of each leaf cell with each display bin. Narrow the window and read again for finer detail. Without WebGL2, choose **Render on CPU** or use slices.
3. Enable **Compare with Init** for full-domain data matching the project, case, executable, input bytes, scalar, units and physical bounds. Views share a camera and scale and label each time and sampling method separately. Turn on **Fixed range** to compare across frames. Point samples and leaf averages may differ even at the same time.
4. Select a ray and click **Inspect raw point and column**. The point comes from the stored FP64 cell. The line integral sums the stored scalar times the chord length through each cell along the clipped ray, in field units times cm. Opacity controls the display. These views do not measure observed brightness or establish conservation.

![Sedov pressure shown in a common view. Init point samples at left and Plotfile volume means at right](images/studio-sedov-comparison.png)

Both panels show Sedov pressure at zero time. Check the position and extent of the heated region before following later frames. The labels identify point samples on the left and volume means on the right.

### Track the selected Run

Choose **View Plotfiles** in the Run bar or **Saved run history**. **Pause tracking** holds the verified frame. Select another **Publication** to inspect it, or **Follow latest** to resume. Closing the viewer or cancelling a read leaves the calculation running. A restart has its own history. Fast output can skip intermediate frames. The viewer reports skipped indices and keeps the first notice plus the newest 31. For missing notices, **Rescan outputs** finds candidates in the Run's output locations. **Verify file** checks the embedded Run identity. The scan reports when it reaches its limits. Open files from older executables manually under **Workspace → Plotfile**.

![A one-dimensional SRHD Run showing the published density profile and file identity](images/studio-srhd-tracking.png)

Check the displayed frame, time and model before inspecting a stored cell. The curve shows display means. The point inspector reads the original cell value.

For periodic output, set `plt_dt` or `plt_dstep` to a positive value. For a missing scalar, add it to `plt_variables` on the next run. The project reader accepts files up to 64 MiB. 3D volumes allow up to 8,192 leaf blocks, 524,288 cells and 64³ display bins. For larger data, reduce the set of output fields or use an external analysis tool.

## Paths on Linux and Windows

| Where the path is used | What to enter |
| --- | --- |
| Project, compiler or executable location | A path native to the running OS: `/home/user/ARCH` on Linux, `C:/work/ARCH` on Windows |
| Studio config, Plotfile or Save As field | A project-relative path using `/`, such as `simulation/Sod/Sod_beginner.par` |
| `.par` output, restart or table setting | A path relative to the calculation's working directory, or an absolute path for that OS |

Studio runs Core from the project root. A CLI run uses the terminal's current directory. Thus `out_dir = output/first_sod` is relative to that working directory, **not to the directory containing the `.par` file**.

When moving a Linux `.par` to Windows, check `out_dir`, `restart_file` and EOS/network table paths. `/mnt/c/work/ARCH` is a WSL path; native Windows uses `C:/work/ARCH`. Changing separators alone does not translate the path. Project-relative paths are the easiest way to share inputs.

Keep parameter files in UTF-8; LF and CRLF are accepted. Write path values using `.par` syntax, without copying shell quoting or relying on shell variable expansion. Quote command-line arguments that contain spaces. Use separate build directories, CMake caches and ABI dependencies for each OS/toolchain.
