# Studio and Host tests

Use Node 24+ and install the native tools from the [build guide](../../docs/guides/Build.md). From `studio/`:

```bash
npm ci
npm run lint
npm run build
npm test
```

`npm run build` includes TypeScript checking. `npm run typecheck` checks types without producing assets. The complete test suite includes `host-*.test.ts`; `npm run test:host` selects a diagnostic subset.

The desktop dependency fixture runs both Ninja and Unix Makefiles on Linux,
and Ninja on Windows. It checks shared installs and bundles across build
trees, a changed lockfile, missing output and failure recovery. The build
adapter group covers configuration responses, build responses and event order.

## Platform prerequisites

Linux Host fixtures perform real small builds using `/usr/bin/cmake`, `/usr/bin/ninja`, `/usr/bin/c++` and `ld.mold`. Install these tools before running the full suite. Windows native tests use the shared helpers and a private tool context:

| Environment variable | Native test input |
| --- | --- |
| `ARCH_TEST_CMAKE`, `ARCH_TEST_NINJA` | Absolute paths to native CMake and Ninja |
| `ARCH_TEST_CXX`, `ARCH_TEST_RC`, `ARCH_TEST_OBJDUMP` | GCC/UCRT64 C++ compiler, resource compiler and objdump |
| `ARCH_TEST_SUPERVISOR`, `ARCH_TEST_PUBLISHER` | Built `arch_windows_process.exe` and `arch_windows_build_publish.exe` |
| `ARCH_TEST_TERMINAL` | Windows Terminal executable for terminal handoff tests |
| `PATH` | Matching compiler/runtime DLL directories and required Windows tools |

Use native Windows paths for these tools. Pass compiler paths to CMake with forward slashes, including the resource compiler. Limit `PATH` to existing directories from the matching toolchain. The private tool loader checks each directory.

CUDA profile tests additionally use `ARCH_TEST_NVCC`, `ARCH_TEST_MSVC`, `ARCH_TEST_CUDA_ROOT` and `ARCH_TEST_CUDA_TOOLS`. Prepare the [MSVC environment](../../docs/guides/Build.md#windows-cuda-installation) and build the CUDA desktop preset, including both helper executables. Set `ARCH_TEST_CUDA_TOOLS` to the **JSON contents** of the generated `studio/windows-tools.json` in that build directory. From the project root in PowerShell, use

```powershell
$env:ARCH_TEST_CUDA_TOOLS = Get-Content -LiteralPath 'build/windows-desktop-with-cuda/studio/windows-tools.json' -Raw
```

The terminal handoff fixture creates a separate confirmation ID for each launch. Its Host exits after writing the receipt. The Worker must retain its output lock, reject an overlapping run and drain its Job before a new run can start.

## Selection and coverage

`run-platform.mjs` enumerates root `*.test.ts` files with TAP output and one file worker. On Linux, six declared Windows-only files are reported as `NOT_APPLICABLE` on stderr, including generated native tool environments. Shared and mixed files, including `host-windows-run.test.ts`, still run. Unknown files are selected by default; an empty inventory or stale declared filename fails. Mixed files register platform-specific cases only on the applicable OS.

The tests cover configuration/workspace state, Preview and cancellation, renderer behavior, Plotfile queries, controlled builds and Run/Restart lifecycle. Native Electron window, file-dialog and packaged-runtime checks supplement this suite; their coverage is listed in [platform support](../../docs/releases/PlatformSupport.md).

Run preparation tests bind Core's `--check-run` response to saved bytes and the selected executable, reject unavailable providers and contradictory readiness, and recheck the backend and output targets at confirmation. Native integration also exercises the generated Windows environment against a real Core; POSIX executable fixtures do not substitute for that check.

Hosted CI runs the complete applicable Linux suite, lint and typed production build. Its result checker requires a nonempty report with no failed or skipped tests. The [workflow guide](../../.github/workflows/README.md) describes change selection and diagnostic artifacts.

## Model selection and managed plots

The [build selection tests](hydro-configure.test.ts) compare the local CMake
cache with a separately identified binary. The [leaf tests](native-volume.test.ts)
check volume means and native chords. [Frame tests](plot-volume-view.test.ts)
and [history tests](plot-history.test.ts) cover pinned Init comparisons,
missing receipts, replaced files and restart identity.

After building the desktop or Linux Core, run the [managed process check](../../validation/srhd/studio_run.mjs)
with a new output project. For example, from the repository root with
Studio dependencies installed and a dual-model Linux CPU build, run

```bash
node validation/srhd/studio_run.mjs /tmp/arch-new-run \
  build/linux-core/bin/ARCH SrWave simulation/SrWave/SrWave.par cpu srhd
node validation/srhd/studio_run.mjs /tmp/arch-3d-run \
  build/linux-core/bin/ARCH Sedov --sedov-volume cpu newtonian
```

This uses a real supervisor process and reopens the resulting project in a
second Host. The SrWave case also restarts from a checkpoint. The [Sedov scene](../../validation/io/studio_volume.mjs)
checks the binary volume channel and compares a pressure column against three
independent rows of native cells across a refinement boundary. Windows needs
the generated desktop tool manifest, supervisor and runtime libraries.

With WebGL2 available, run the local Electron executable from the project
root. Use an unused directory for the private profile. This optional test
checks actual framebuffer values. It does not change application settings.

```bash
studio/node_modules/electron/dist/electron validation/io/verify_plotfile_raycaster.cjs /tmp/arch-test-gl
```

The [shader probe](../../validation/io/verify_plotfile_raycaster.cjs)
uses a non-cubic ramp, clipped projections, constant and layered media and
a central chord through a ball. On Windows use the equivalent electron.exe.
If WebGL2 is unavailable, check **Render on CPU** in the application and
report the graphics test separately.

## Fixtures and outputs

[fixtures/](fixtures/README.md) contains bounded regression inputs, including a pinned 14 KiB CPU Sod Plotfile. CI hydrates that LFS fixture through the fixed-pointer cache action and verifies size and SHA-256 before Node execution. Local testing uses the matching hydrated file.

`tools/compareRestartCheckpoints.mjs` compares selected checkpoint files. `tools/import_cellular.py` imports its recorded sample dataset for development. Generated scientific files belong in a local output directory.

Core tests live in [tests/](../../tests/README.md), and independent scientific references and runners in [Validation](../../validation/README.md). Portable desktop packages include production assets, Host imports and required runtime source; they exclude this test tree.
