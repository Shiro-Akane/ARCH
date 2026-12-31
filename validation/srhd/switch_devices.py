"""Check both models, crossing devices and fresh processes on a real GPU.
Run with the science Python environment. Arguments are a fresh directory,
the CUDA-enabled BOTH executable and a CPU-only SRHD reference executable.
Pass a CUDA SRHD-only executable as argument four for the full device test.
Omit it only for a BOTH build configured with ARCH_ENABLE_SRHD_CUDA=OFF.
"""
import json
from pathlib import Path
import sys

from device import compare, resources
from runtime import metadata, same, set_params
from stellar import check_integrals, summary
from switch import newton_budget
from switch_io import BURN, END, SR, TEXT, compare_plans, coupled_compare, identity, launch, plan, resume, same_newton


def main(root, exe, sr_reference, sr_device=None):
    root.mkdir(parents=True,exist_ok=False)
    validator = exe.parents[1] / "arch_cuda_single_level_validation"
    cuda_text = set_params(TEXT,compute_backend="cuda")
    auto_text = set_params(TEXT,compute_backend="auto")
    cpu = launch(exe,root/"cpu",TEXT)
    gpu = launch(exe,root/"cuda",cuda_text)
    assert plan(cpu)["resolved"] == "cpu" and plan(gpu)["resolved"] == "cuda"
    assert metadata(exe,gpu.parents[1],auto_text,case=BURN,backend=None)["resolvedBackend"] == "cuda"
    for out in (cpu,gpu):
        print(out.parents[1].name,"steps",newton_budget(validator,out), flush=True)

    checks = {}
    checks["continuous"] = coupled_compare(validator,cpu,gpu,END)
    for name, text, dst in (("cpu",TEXT,cpu),("cuda",cuda_text,gpu)):
        for source, origin in (("cpu",cpu),("cuda",gpu)):
            route = source+"-to-"+name
            out = launch(exe,root/route,resume(text,origin))
            assert plan(out)["resolved"] == name
            # Same-backend continuations also have to reproduce the controller.
            checks[route] = coupled_compare(validator,dst,out,None if name==source else END)
            print(route,"passed",flush=True)
    (root/"comparisons.json").write_text(json.dumps(checks,indent=2,allow_nan=False))
    ref = launch(sr_reference,root/"sr-only",SR)
    trial = launch(exe,root/"sr-in-both",SR)
    same(ref,trial)
    compare_plans(exe,cpu,trial)
    selected = set_params(SR,compute_backend="cuda")
    assert set_params(cuda_text,hydro_model="srhd") == selected
    auto = metadata(exe,trial.parents[1],SR,case=BURN,backend="auto")
    if sr_device is None:
        assert auto["resolvedBackend"]=="cpu" and "-DARCH_ENABLE_SRHD_CUDA=ON" in auto["fallbackReason"]
        launch(exe,root/"no-sr-cuda",selected,reject=["SRHD CUDA","-DARCH_ENABLE_SRHD_CUDA=ON"])
        print("SRHD device solver omitted, explicit CUDA rejected before output.",flush=True)
        return
    assert auto["resolvedBackend"] == "cuda"
    both = launch(exe,root/"sr-device",selected)
    alone = launch(sr_device,root/"sr-device-only",selected)
    same(both,alone)
    assert identity(both)==identity(alone)
    compare_plans(exe,gpu,both,"cuda")
    again = launch(exe,root/"newtonian-again",set_params(selected,hydro_model="newtonian"))
    same_newton(validator,gpu,again)
    assert plan(again)==plan(gpu) and identity(again)==identity(gpu)
    report = {"cpu-cuda":compare(trial,both)}
    for out in (both,alone):
        history = check_integrals(out,5)
        stats = summary(out,working_directory=out.parents[1])
        assert stats["rejected"] == stats["repairs"] == 0
        assert stats["heat_stages"] == 2*stats["steps"] and stats["accepted_substeps"]>0
        assert stats["peak_heat_flux"]>0 and stats["peak_face_heat_flux"]>0
        assert stats["heat_interfaces"]>0 and stats["reaction_calls"]==stats["heat_points"]
        assert 0 < stats["min_conductivity"] <= stats["peak_conductivity"]
        assert stats["max_relaxation_cfl"]<=.8
        assert history[0][1]==5 and history[-1][1]==8 and history[-1][2]>0
        report[out.parents[1].name] = resources(out,log_dir=out.parents[1])
    runs = [("cpu",exe,trial,SR), ("cuda",exe,both,selected), ("only",sr_device,alone,selected)]
    for origin, _, source, _ in runs:
        for dest, binary, endpoint, text in runs:
            route = "sr-"+origin+"-to-"+dest
            out = launch(binary,root/route,resume(text,source))
            assert plan(out)["resolved"] == plan(endpoint)["resolved"]
            if (origin=="cpu") == (dest=="cpu"):
                same(endpoint,out)
                report[route] = "bitwise"
            else:
                report[route] = compare(endpoint,out,all_outputs=False)
    (root/"srhd.json").write_text(json.dumps(report,indent=2,allow_nan=False))
    print("CUDA one-line model switch and nine SRHD continuations passed.",flush=True)


if __name__=="__main__":
    main(*(Path(p).resolve() for p in sys.argv[1:]))
