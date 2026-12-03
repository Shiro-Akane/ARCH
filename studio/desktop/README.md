# Desktop launcher and packaging

[Build and launch](../../docs/guides/Build.md#build-and-launch-the-desktop) · [Windows tool setup](../../docs/guides/Build.md#windows-tool-configuration) · [User guide](../../docs/guides/Studio.md)

The Electron Main process owns the window, native dialogs and private Host bootstrap. The renderer uses a preload bridge and typed loopback requests; the standalone Node Host owns project operations. Scientific execution remains in ARCH Core.

## Project selection

Launcher fields and command-line arguments select Project, Existing build directory, Binary, Registered model, Source and Configuration. Project-relative source/configuration selections are checked against the selected root. `--source` binds a registered `.cpp` under `simulation/`; Compile/Build updates the executable after source changes.

Launching without arguments opens the empty project chooser, including when the current directory is an ARCH checkout. It starts no Host and loads no model, parameter file or Core runtime. Explicit CLI arguments keep their project-selection behavior.

`--build-dir` explicitly selects an existing in-project Ninja ARCH build. Its source, output and CPU/CUDA bindings are validated. Missing binaries leave Core actions unavailable while the workbench opens.

Studio starts Core at the project root, which is also the base for relative paths inside `.par`. Native dialogs translate in-project selections into the shared forward-slash relative form.

## Runtime and shutdown

Generated source launchers use the Node selected during CMake configuration. Portable packages use their bundled Host runtime unless `ARCH_STUDIO_NODE` selects another standalone runtime. Native Windows requires x64 Node 24+; Linux uses its native Node runtime.

Before starting a native Windows Host, Main reads explicit `ARCH_STUDIO_WINDOWS_TOOLS` JSON, or the file selected by `ARCH_STUDIO_WINDOWS_TOOLS_FILE`. CMake's source launcher supplies the build-local file automatically. The shared validator checks executable paths, DLL directories, MSVC `INCLUDE`/`LIB`/`LIBPATH` and any listed linked runtime DLLs. Missing DLL diagnostics name the required file. GNU objdump supplies the validated PE inspection format.

[WindowsRuntime.cmake](../../cmake/project/WindowsRuntime.cmake) owns the common dependency/compiler environment and CLI `arch-env.cmd`; [WindowsTools.cmake](../../cmake/studio/WindowsTools.cmake) adds desktop tools to Main's manifest. These settings come from the launch environment, never renderer or project parameters. Setup and portable-package overrides are described in the [build guide](../../docs/guides/Build.md#windows-tool-configuration).

Closing the window cancels owned Preview/Configure work. Active Build can finish before Host shutdown. Confirmed Run/Restart jobs have independent process identity, output reservations and a terminal; Stop targets that owned job. Linux uses process groups, while Windows uses a native Job helper.

## Package layout

[Packaging commands](../../docs/guides/Build.md#package-the-desktop) build a native x64 portable directory. Keep its contents together and launch `arch-studio` on Linux or `arch-studio-bin.exe` on Windows.

For an SSH-only workstation, copy the complete portable directory from a machine with the same OS and x64 architecture. The client needs a graphical session, the Electron system libraries and the system OpenSSH client. The cluster supplies the scientific Core. To make the package on a build machine, use the official native x64 Node 24+ distribution with its license and run the following from the checkout's `studio/` directory.

```sh
npm ci
npm run desktop:package
```

Copy the platform directory under `.local/desktop-release/` to the client. Start the launcher without arguments, then choose the SSH site and its existing build. This packaging path builds only Studio and requires no local ARCH executable, CMake build tree or scientific toolchain.

The package contains Electron, production renderer/Host sources, standalone Host Node and h5wasm. Install the scientific executable and its runtime libraries at the site where Core runs. A local project uses the local build tools and Run terminal. The packager owns its staging directory under `studio/.local`. Generated machine-specific tool paths stay outside the package; a Windows installation selects its own trusted local manifest.

`package.mjs` reads the Electron version from `package.json` and verifies it against the lockfile and installed package. `EnsureElectron.cmake` prepares that runtime. `ARCH_STUDIO_VERSION` sets the package version; its development default is `0.0.0`.

Preserve `LICENSE.arch`, Electron's `LICENSE` and `LICENSES.chromium.html`, `resources/app/runtime/LICENSE.node`, and the dependency notices. Package contents and native startup are checked independently on Linux and Windows.

## Inspect an existing build over SSH

In the launcher, enter the registered **Site**, **Project** and **Existing build** names, then select **Connect read-only**. Studio shows the remote project directory, executable, SHA-256 and compiled case list. If the SSH connection ends, Studio clears the selection. Reconnecting opens a fresh project session.

The desktop uses the system OpenSSH client. Configure a dedicated SSH alias for the approved node, with the verified host key and an identity usable without an interactive prompt. The alias should have no extra port forwards. The desktop reads `ssh-sites.json` in Electron’s user data directory, or the file selected by `ARCH_STUDIO_SSH_SITES`. `ARCH_STUDIO_SSH_CONFIG` optionally selects a specific OpenSSH client configuration. For example, these settings offer one preconfigured build.

```json
{"lab":{"host":"lab-compute","user":"scientist","node":"compute01","projects":{"demo":["cpu"]}}}
```

Build the SSH Host **on your workstation** using the Studio dependencies from the lockfile. Run these commands from `studio/`.

```sh
npm ci
npm run ssh:package-host
```

Copy `.local/ssh-host/arch-studio-ssh-host.mjs` to the approved deployment directory. You can also select the output directory with `npm run ssh:package-host -- <directory>`. The packager checks that the single file imports only Node built-ins. Electron, npm and the renderer dependencies stay on the workstation.

The compute node needs a compatible Linux **Node 24+** executable, the selected ARCH binary and its runtime libraries. Use a site-provided or user-owned Node by absolute path. If the node has no suitable runtime, stage a Linux Node distribution for its architecture and libc in a user-owned directory and check its version inside the allocation. The example below uses that layout. Set up the fixed entry only where the site permits it.

```sh
#!/bin/sh
export ARCH_STUDIO_SSH_POLICY="$HOME/.config/arch-studio/site-policy.json"
exec "$HOME/opt/node24/bin/node" "$HOME/opt/arch-studio/arch-studio-ssh-host.mjs"
```

Keep the existing Ninja build tree at its original project path. The Host checks its cache, target and output before discovering cases. Creating that tree needs the project's C++ toolchain, CMake, Ninja and HDF5 development files. Opening it runs the selected Core's static case query. The site can supply libraries and build tools through its usual modules; Slurm itself only grants and schedules the resources.

The site policy maps project and build names to canonical paths. Keep it with the deployment. The Host checks the operating-system user and node before opening the existing Ninja build. This example describes a dedicated lab machine.

```json
{"site":"lab","user":"scientist","node":"compute01","projects":{"demo":{"root":"/work/ARCH","builds":{"cpu":"build-cpu"}}}}
```

On a scheduled cluster, use the site's approved launch and forwarding procedure inside the allocation. For a site that exports the granted job ID in `SLURM_JOB_ID`, add `"allocation":{"variable":"SLURM_JOB_ID","value":"<granted ID>"}` to the site policy and `"allocation":"<granted ID>"` to the desktop site entry. The Host checks the value in its execution environment. The launcher opens one SSH session with a loopback forward. A refused forward or a changed host key ends the connection attempt.


### Choosing a host on a cluster

Start with the site's rules for the selected account, machine and filesystem. The same site settings support a named interactive host that permits the read-only service, or a compute node with a verified allocation. Use a separate site entry for each approved endpoint. Keep the scheduler's job ID check on endpoints that require an allocation.

Analysis servers may expose a compute filesystem under a different name or mount it read-only. For an existing build, its canonical project and build paths must agree with the paths recorded by CMake, and the binary's runtime libraries must be available on that host. A different mount path is sufficient for reading files, but it cannot authorize adopting or rebuilding a cached tree. For output inspection, use the site's file-transfer procedure to copy the selected Plotfile to a local project, compare its SHA-256 with the producer's copy, and open it with the existing Studio Plotfile reader. This workflow keeps HDF5 inspection on the workstation.
