"""Audit a configured, built ARCH Ninja tree, including inactive model edges.

Set CMAKE_EXPORT_COMPILE_COMMANDS=ON when configuring. Run this after building
ARCH, including after an in-place change to the selected models. Nothing is
rebuilt. The audit follows the selected target, not old files on disk.
"""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import subprocess


def read(*args, cwd):
    return subprocess.check_output(list(map(str, args)), cwd=cwd, text=True, timeout=120)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def cache(build):
    result = {}
    for row in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if row and not row.startswith(("/", "#")) and "=" in row:
            name, value = row.split("=", 1)
            result[name.split(":")[0]] = value
    require(result["CMAKE_GENERATOR"] == "Ninja", "Use a single-configuration Ninja build.")
    return result


# CMake's database includes tests, helper targets and excluded objects. A
# source may appear many times. Match the actual output of each compile.
OBJECT = re.compile(r'CMakeFiles/[^/"\s]+\.dir/[^"\s]*?\.(?:obj|o)(?=\s|"|$)')


def outputs(commands):
    return {match[0] for line in commands.replace("\\", "/").splitlines()
            if re.search(r'\s[-/]c\s', line) for match in OBJECT.finditer(line)}


def source_map(build, src, active):
    owners = {}
    for row in json.loads((build / "compile_commands.json").read_text(encoding="utf-8")):
        cmd = row["command"]
        names = outputs(cmd) & active
        if not names:
            continue
        require(len(names) == 1, "Ambiguous compile entry: " + cmd)
        name = names.pop()
        require(name not in owners, "Duplicate object owner: " + name)
        path = (Path(row["directory"]) / row["file"]).resolve()
        try:
            rel = path.relative_to(src).as_posix()
        except ValueError:
            rel = str(path)
        owners[name] = (rel, cmd)
    require(owners, "No matching compilation commands for ARCH.")
    missing = [key for key in active - owners.keys() if key.startswith("CMakeFiles/arch_")]
    require(not missing, "Missing compile records: " + str(missing))
    return owners


def verify_sources(owners, newtonian, srhd, device):
    paths = [path for path, _ in owners.values() if path.startswith(("src/", "simulation/"))]
    # Newtonian CUDA intentionally splits the two flux families of each
    # EOS. Preserve those independent specializations in NEWTONIAN and BOTH.
    split = {"src/cuda/runtime/hydro/CudaBackendHydro"+eos+".cu"
             for eos in ("Ideal", "Helm", "Tabular3", "Tabular4")}
    for path, count in Counter(paths).items():
        if path in split:
            families = [re.findall(r'[-/]DARCH_CUDA_HYDRO_FLUX_FAMILY([12])\b', cmd)
                        for source, cmd in owners.values() if source == path]
            require(sorted(families) == [["1"], ["2"]], "Incorrect flux split for " + path)
        else:
            require(count == 1, "Multiple production objects for " + path)
    if newtonian and any(p.endswith(".cu") for p in paths):
        require(split <= set(paths), "Missing Newtonian CUDA hydro backend.")
    require(("src/driver/srhd/Evolution.cpp" in paths) == srhd, "Wrong SRHD execution owner.")
    require(any(p.endswith("/DispatchHydro.cpp") for p in paths) == newtonian,
            "Wrong Newtonian execution owner.")
    if not srhd:
        require(not any("/srhd/" in p for p in paths), "Unexpected SRHD implementation.")
    if not newtonian:
        for path in paths:
            require(not any(k in path for k in ("/gravity/", "/multigrid/", "/elliptic/")),
                    "Unexpected Newtonian dependency: " + path)
    registrations = {"HydroModel.cpp", "SolverDispatch.cpp", "ProblemHelper.cpp", "Preview.cpp"}
    devices = {"HydroModel.cpp", "Evolution.cpp"} if srhd else set()
    for path, command in owners.values():
        for flag, allowed, enabled in (
            ("NEWTONIAN", registrations, newtonian), ("SRHD", registrations, srhd),
            ("SRHD_CUDA", devices, device),
        ):
            values = re.findall(r'[-/]DARCH_REGISTER_'+flag+r'=([0-9]+)', command)
            expected = [str(int(enabled))] if Path(path).name in allowed else []
            require(values == expected, "Wrong " + flag + " registration in " + path)
        if path.endswith(".cu") or path.startswith("src/") and "/srhd/" in path:
            require("/fp:strict" in command or
                    ("-fno-fast-math" in command and "-ffp-contract=off" in command),
                    "Missing strict host FP policy: " + path)
        if path.endswith(".cu"):
            require(all(flag in command for flag in
                        ("--fmad=false", "--ftz=false", "--prec-div=true", "--prec-sqrt=true"))
                    and "--use_fast_math" not in command, "Unsafe device FP policy: " + path)
    require(registrations <= {Path(path).name for path in paths}, "Missing registration consumer.")


def verify_initializer_headers(owners, ninja, newtonian, srhd):
    """Only inspect dependencies of objects linked into the selected model."""
    if newtonian and srhd:
        return
    entry_points = {"src/api/preview/Preview.cpp", "src/core/problem/ProblemHelper.cpp",
                    "src/driver/SolverDispatch.cpp"}
    selected = {path: obj for obj, (path, _) in owners.items() if path in entry_points}
    require(selected.keys() == entry_points, "Missing a model initialization entry point.")
    excluded = ("/src/driver/srhd/", "/src/numerics/srhd/") if newtonian else (
        "/src/numerics/state/NewtonianState.h", "/src/numerics/state/NewtonianThermodynamics.h",
        "/src/api/preview/InitialMesh.h",
        "/src/driver/initialization/InitialMesh.h", "/src/core/problem/InitialStateConversion.h",
    )
    for path, obj in selected.items():
        lines = ninja("-t", "deps", os.path.normpath(obj)).replace("\\", "/").splitlines()
        require(lines and "(VALID)" in lines[0], "Rebuild ARCH before checking dependencies of " + path)
        headers = ["/" + row.strip() for row in lines[1:] if row.strip().endswith((".h", ".hpp", ".cuh"))]
        require(any("/src/" in name for name in headers), "No project header dependencies for " + path)
        extra = [name for name in headers if any(part in name for part in excluded)]
        require(not extra, "Unselected model headers in " + path + ": " + ", ".join(extra))


def heavy_owner(ninja, name):
    # Ninja uses native separators. outputs() has already normalized the
    # target name extracted from the command and the compile database.
    _, separator, edge = ninja.replace("\\", "/").partition("\nbuild " + name + ":")
    if not separator:
        return False
    settings = edge.partition("\n\n")[0].splitlines()
    return any(line.strip() == "pool = arch_cuda_heavy" for line in settings)


def verify_device(build, cache_entries, owners, run, newtonian, device):
    cuda = cache_entries["ARCH_ENABLE_CUDA"].upper() in ("ON", "1", "TRUE", "YES")
    sources = [p for p, _ in owners.values() if p.endswith(".cu")]
    require(bool(sources) == cuda, "CUDA request differs from actual NVCC inputs.")
    names = {Path(p).name for p in sources if "/cuda/srhd/" in p}
    require(names == ({"Transport.cu", "Reaction.cu"} if device else set()), "SRHD CUDA owners differ.")
    if not newtonian:
        require(len(sources) == len(names), "Unexpected NVCC input in SRHD-only build.")
    if device:
        staged = outputs(run("-t", "commands", "arch_cuda_srhd"))
        require(staged and staged <= owners.keys(), "Staged objects are absent from the final closure.")
        expected = {"device_eos_owner_utils.cpp", "device_species_owner.cpp", "helm_eos_device_owner.cpp",
                    "DeviceStep.cpp", "Transfer.cpp", "Regrid.cpp", *names}
        require(len(staged) == len(expected) and {Path(owners[k][0]).name for k in staged} == expected,
                "Unexpected object in staged SRHD build: " + str(sorted(staged)))
    ninja = (build / "build.ninja").read_text(encoding="utf-8")
    require(("\nbuild arch_cuda_srhd: " in ninja) == device, "Unexpected staged SRHD target.")
    for name, (path, _) in owners.items():
        if not path.startswith("src/cuda/srhd/"):
            continue
        require(device, "Unexpected SRHD device code: " + path)
        require(heavy_owner(ninja, name),
                "SRHD object escaped the heavy job pool: " + name)
    return sources


def main(build, requested, device):
    config = cache(build)
    src = Path(config["CMAKE_HOME_DIRECTORY"]).resolve()
    require(config["ARCH_HYDRO_MODELS"] == requested, "Model selection differs from the request.")
    newtonian, srhd = requested != "SRHD", requested != "NEWTONIAN"
    def ninja(*args):
        return read(config["CMAKE_MAKE_PROGRAM"], *args, cwd=build)
    commands = ninja("-t", "commands", "ARCH")
    owners = source_map(build, src, outputs(commands))
    verify_sources(owners, newtonian, srhd, device)
    verify_initializer_headers(owners, ninja, newtonian, srhd)
    sources = verify_device(build, config, owners, ninja, newtonian, device)
    binary = Path(config.get("ARCH_RUNTIME_OUTPUT_DIRECTORY") or build/"bin") / (
        "ARCH.exe" if os.name == "nt" else "ARCH")
    data = json.loads(read(binary, "--list-cases", cwd=src))
    cases = [item["caseId"] for item in data["cases"]]
    require(len(cases) == len(set(cases)), "Duplicate executable case registration.")
    require(("SrWave" in cases) == srhd and ("Sod" in cases) == newtonian and
            {"BurnGradient", "BurnOneZone"} <= set(cases), "Incorrect model-specific case selection.")
    # Compare the build's knowledge of omitted cases with the executable's
    # independent static registrations. A Newtonian solver also admits
    # unlisted user cases. SRHD-only builds require a qualified Init.
    catalog = (build / "generated/BuiltinHydroCases.inc").read_text(encoding="utf-8")
    builtin = {}
    for line in catalog.splitlines():
        entry = re.fullmatch(r'\s*\{"([^"]+)", HydroCase::(Newtonian|Wave|Burn)\},', line)
        require(entry is not None, "Malformed built-in case entry: " + line)
        key, profile = entry.groups()
        require(key not in builtin, "Duplicate built-in case: " + key)
        builtin[key] = {"Newtonian": newtonian, "Wave": srhd, "Burn": True}[profile]
    require(all((key in cases) == selected for key, selected in builtin.items()),
            "Built-in case metadata and executable registrations disagree.")
    if not newtonian:
        require(set(cases) == {key for key in builtin if builtin[key]},
                "An unqualified case reached an SRHD-only executable.")
    schema = json.loads(read(binary, "--config-schema", cwd=src))
    parameters = [item for item in schema["parameters"] if item["key"] == "hydro_model"]
    require(len(parameters) == 1, "Expected one hydro_model declaration.")
    options = parameters[0]["options"]
    for model, expected in (("newtonian", newtonian), ("srhd", srhd)):
        entries = [item["available"] for item in options["choices"] if item["value"] == model]
        require(len(entries) == 1 and entries[0] is expected, "Incorrect executable model: " + model)
    require(options["srhdCudaAvailable"] is device, "Incorrect SRHD device capability.")
    print(json.dumps(dict(model=requested, cases=sorted(cases), objects=len(owners),
                          cuda_sources=sorted(sources), binary_bytes=binary.stat().st_size), indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("model", choices=["NEWTONIAN", "SRHD", "BOTH"])
    parser.add_argument("--srhd-cuda", action="store_true", help="expect the SRHD device solver")
    args = parser.parse_args()
    main(args.build.resolve(), args.model, args.srhd_cuda)
