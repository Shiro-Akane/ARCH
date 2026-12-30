"""Check Newtonian CPU/CUDA continuity in a BOTH build with a real device.
Run with the science Python environment. Arguments are a fresh directory,
the CUDA-enabled BOTH executable, and a CPU-only SRHD reference executable.
"""
import json
from pathlib import Path
import sys

from runtime import metadata, same, set_params
from switch import newton_budget
from switch_io import BURN, END, SR, TEXT, compare_plans, coupled_compare, launch, plan, resume


def main(root, exe, sr_reference):
    root.mkdir(parents=True,exist_ok=False)
    validator = exe.parents[1] / "arch_cuda_single_level_validation"
    cuda_text = set_params(TEXT,compute_backend="cuda")
    auto_text = set_params(TEXT,compute_backend="auto")
    cpu = launch(exe,root/"cpu",TEXT)
    gpu = launch(exe,root/"cuda",cuda_text)
    assert plan(cpu)["resolved"] == "cpu" and plan(gpu)["resolved"] == "cuda"
    assert metadata(exe,gpu.parents[1],auto_text,case=BURN)["resolvedBackend"] == "cuda"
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
    launch(exe,root/"no-sr-cuda",set_params(SR,compute_backend="cuda"),reject=["SRHD","CPU"])
    print("SRHD remained on CPU and rejected an explicit CUDA request before output.",flush=True)


if __name__=="__main__":
    main(*(Path(p).resolve() for p in sys.argv[1:]))
