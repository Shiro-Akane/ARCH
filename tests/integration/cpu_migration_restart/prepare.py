"""Prepare the opt-in Linux CPU MPI fixture outside the source tree."""
import argparse
import hashlib
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    out = parser.parse_args().output.resolve()
    out.mkdir(parents=True, exist_ok=False)

    native = (ROOT / "tests/host/amr/test_distributed_hydro_stage.cpp").read_text()
    start = native.index("struct MacroFieldWitness {")
    end = native.index("amr::AmrEndpoint leaf_endpoint(", start)
    witnesses = native[start:end]
    driver = (ROOT / "src/driver/io/DriverIO.cpp").read_text()
    start = "namespace arch::driver {"
    signature = ("void DriverIO::write_checkpoint(double dt_burn_global, bool resume_after_regrid,\n"
                 "    const std::function<void(OutputPhase)>& observer)\n{\n")
    if driver.count(start) != 1 or driver.count(signature) != 1:
        raise ValueError("DriverIO checkpoint entry has changed")
    driver = driver.replace(start, '#include "MigrationRestartExperiment.h"\n\n' + start)
    driver = driver.replace(signature, signature + "    arch::migration_restart_test::before_checkpoint(runtime, ctrl);\n")
    # These hashes identify the exact test source covered by the published results.
    for name, contents, expected in (
        ("NativeRollbackWitnesses.inc", witnesses, "b5ac09d303a2bc25ce2868f8ae3005b85d1f2723b5a4000bd62102de902e44e3"),
        ("DriverIOExperiment.cpp", driver, "32949f6b8277bab60ed472790785f7e3021b8ac8884c686f7f2f787d788d0d3f"),
    ):
        if hashlib.sha256(contents.encode()).hexdigest() != expected:
            raise ValueError(f"Source differs from the qualified fixture: {name}")
        (out / name).write_text(contents)
    for name in ("MigrationRestartExperiment.h", "overlay.cmake"):
        shutil.copyfile(HERE / name, out / name)

if __name__ == "__main__":
    main()
