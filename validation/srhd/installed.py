"""Verify a fresh Runtime prefix against the selected source tree and model set."""
import argparse
import filecmp
import json
import os
from pathlib import Path
import subprocess
import tempfile


def require(value, message):
    if not value:
        raise ValueError(message)


def verify(prefix, models):
    src = Path(__file__).resolve().parents[2]
    exe = prefix / "bin" / ("ARCH.exe" if os.name == "nt" else "ARCH")
    data = prefix / "share/arch"
    examples = data / "simulation"
    newtonian, srhd = models != "SRHD", models != "NEWTONIAN"

    def invoke(cwd, *args, text=None):
        result = subprocess.run([exe, *args], cwd=cwd, text=True, input=text, timeout=180,
                                errors="replace", capture_output=True)
        require(result.returncode == 0, f"{args} failed: {result.stderr[-600:]} {result.stdout[-600:]}")
        return result.stdout

    def matches(path):
        require(filecmp.cmp(src/path, data/path, shallow=False), f"Installation differs at {path}")

    for asset in ("helmholtz/helm_table.dat", "baryon/eos2.tab", "baryon/eos4.tab"):
        path = Path("EOS_toolkit/tables") / asset
        with (data/path).open("rb") as handle:
            require(not handle.read(80).startswith(b"version https://git-lfs.github.com/"),
                    f"Materialize the Git LFS object before installing {asset}.")
        matches(path)
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md", "THIRD_PARTY_NOTICES.zh-CN.md",
                 "EOS_toolkit/tables/baryon/LICENSE-CC-BY-4.0.txt"):
        matches(name)

    registry = json.loads(invoke(data, "--list-cases"))["cases"]
    names = {c["caseId"] for c in registry}
    require(len(names) == len(registry) and ("Sod" in names) == newtonian
            and ("SrWave" in names) == srhd and "BurnGradient" in names, "Unexpected case registry.")
    active = []
    for path, enabled in (("Sod/Sod_beginner.par", newtonian), ("Sod/Sod.par", newtonian),
                          ("SrWave/SrWave.par", srhd), ("BurnGradient/SrBurn.par", srhd),
                          ("BurnGradient/ModelSwitch.par", srhd and newtonian)):
        require((examples/path).exists() == enabled, "Unexpected example selection: " + path)
        if enabled:
            matches(Path("simulation")/path)
            active.append(path)

    for path in active:
        case = path.split("/")[0]
        text = (examples/path).read_text(encoding="utf-8")
        expected = "newtonian" if case == "Sod" or path.endswith("/ModelSwitch.par") else "srhd"
        variants = [(text, expected)]
        if path.endswith("/ModelSwitch.par"):
            variants.append((text.replace("hydro_model = newtonian", "hydro_model = srhd"), "srhd"))
        for config, model in variants:
            plan = json.loads(invoke(data, "--check-run", case, "--config-stdin", text=config))
            require(plan["status"] == "ok" and plan["data"]["hydroModel"] == model,
                    f"Wrong installed preflight for {path} and {model}.")
        # The two ideal-gas examples need no table in their working directory.
        if path in ("Sod/Sod_beginner.par", "SrWave/SrWave.par"):
            with tempfile.TemporaryDirectory(prefix="arch-installed-") as folder:
                invoke(folder, case, str(examples/path))
                plots = list(Path(folder).rglob("*_plt_*.h5"))
                require(len(plots) >= 2, f"No evolved Plotfile from installed {case}.")
    print(json.dumps({"models": models, "examples": active, "registered": len(names)}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path)
    parser.add_argument("models", choices=["NEWTONIAN", "SRHD", "BOTH"])
    arguments = parser.parse_args()
    verify(arguments.prefix.resolve(), arguments.models)
