"""Verify the two-rank Sedov migration/restart experiment; optionally compare placements."""
import argparse
import hashlib
import itertools
import json
from pathlib import Path

import h5py
import numpy as np

from run import digest

FIELDS = {"rho", "mom_u", "mom_v", "mom_w", "eng", "enuc_rate", "X", "rhoX"}
CONSERVED = FIELDS - {"X", "enuc_rate"}
ARMS = ("control", "fault", "resume-control", "resume-fault")

def require(ok, message):
    if not ok:
        raise ValueError(str(message))

def param_values(text):
    pairs = [line.split("#", 1)[0].strip() for line in text.splitlines()]
    parsed = {}
    for line in filter(None, pairs):
        k, v = (s.strip() for s in line.split("=", 1))
        require(k not in parsed, f"Duplicate parameter {k}")
        parsed[k] = v
    return parsed

def value_id(v):
    a = np.asarray(v)
    if a.dtype.hasobject:
        payload = tuple(a.reshape(-1).tolist())
    else:
        payload = hashlib.sha256(a.tobytes()).hexdigest()
    return a.dtype.str, a.shape, payload

def checkpoint(folder, binary):
    rows = [line.split() for line in (folder/"manifest.txt").read_text().splitlines()]
    require(rows[0] == ["ARCH_OUTPUT_COLLECTION", "1"] and rows[-1] == ["end"], folder)
    meta = {k: v for k,v in (row for row in rows[1:-1] if len(row) == 2)}
    require((meta["binary"], meta["kind"], meta["ranks"]) == (binary, "checkpoint", "2"), folder)
    shards = [row[1:] for row in rows if row[0] == "shard"]
    require(sorted(r for r, *_ in shards) == ["0", "1"], folder)
    identity, totals, owners = {}, {}, {}
    for rank, n, size, sha in shards:
        path = folder/f"rank-{rank}"/"state.h5"
        require(path.stat().st_size == int(size) and digest(path) == sha, path)
        with h5py.File(path) as h:
            require(set(h["Data"]) == FIELDS and int(h.attrs["step"]) == int(meta["step"]), path)
            require(np.float64(h.attrs["time"]).view(np.uint64).item() == int(meta["time_bits"]), path)
            keys = list(zip(*(h["Blocks"][k][...] for k in ("level","logical_x1","logical_x2","logical_x3"))))
            require(len(keys) == int(n) and len(keys) == len(set(keys)) and not (set(keys) & owners.keys()), path)
            owners.update((k,int(rank)) for k in keys)
            # The published unit cube has 7 x 2 x 2 roots and 16^3 cells per block.
            volume = np.power(np.longdouble(0.125), h["Blocks/level"][...]) / (28 * 4096)
            def read_object(name, obj):
                identity[(rank,name,"attributes")] = {k:value_id(v) for k,v in obj.attrs.items()}
                if isinstance(obj, h5py.Dataset):
                    a = obj[...]
                    identity[(rank,name,"data")] = value_id(a)
                    if name.startswith("Data/") and name[5:] in CONSERVED:
                        require(a.shape[-2:] == (int(n),4096), path)
                        integral = (a.sum(axis=-1,dtype=np.longdouble)*volume).sum(axis=-1,dtype=np.longdouble)
                        totals[name] = totals.get(name,0) + integral
            read_object("/",h)
            h.visititems(read_object)
    return dict(identity=identity, owners=owners, totals=totals, meta=meta)

def inspect(root, placement):
    base = param_values(Path(__file__).with_name("sedov.par").read_text())
    result, selected, binary = {}, {}, None
    for arm in ARMS:
        lane = root/arm
        resumed = arm.startswith("resume-")
        params = param_values((lane/"run.par").read_text())
        expected = dict(base, out_dir=str(lane/"output"))
        if resumed:
            ck = root/arm.removeprefix("resume-")/"output/AMR_chk_0001.collection"
            expected.update(restart="true",restart_file=str(ck))
        require(expected == params, f"{arm}: scientific or restart input changed")
        records = [json.loads((lane/f"rank-{i}.json").read_text()) for i in (0,1)]
        hosts = [r["host"] for r in records]
        require((hosts[0] == hosts[1]) == (placement == "single"), (arm,hosts))
        for i, r in enumerate(records):
            require(r["local_rank"] == (i if placement == "single" else 0), (arm,i))
            require(r.get("rank",r.get("world_rank")) == i and r["parameter_sha256"] == digest(lane/"run.par"), (arm,i))
            binary = binary or r["binary_sha256"]
            require(r["binary_sha256"] == binary, (arm,i))
            require("Simulation Done. Total Steps: 12" in (lane/f"rank-{i}.log").read_text(), (arm,i))
            trace = lane/f"rank-{i}.jsonl"
            events = [json.loads(l) for l in trace.read_text().splitlines()] if trace.exists() else []
            phases = [] if resumed else (["before_transfer","rollback_verified","retry_committed"] if arm == "fault"
                                         else ["before_transfer","transfer_committed"])
            require([v["phase"] for v in events] == phases, (arm,i,phases))
            if resumed:
                continue
            first, last = events[0], events[-1]
            key = tuple(first[k] for k in ("level","x","y","z"))
            require(all(v["pid"] == r["pid"] and v["step"] == 4 and
                        tuple(v[k] for k in ("level","x","y","z")) == key for v in events), (arm,i))
            require((first["source"],first["dest"],first["source_selected_refine_flag"]) == (1,0,0), (arm,i))
            require(first["owned_here"] == (i==1) and last["owned_here"] == (i==0), (arm,i))
            require(selected.setdefault(arm,key) == key, (arm,i))
            if arm == "fault":
                rollback = events[1]
                require(rollback["rollback_state_verified"] and rollback["caught"] and rollback["hook_hits"] == int(i==0), (arm,i))
                require(rollback["reason"] == ("test receiver rejected activated ownership" if i==0 else "MPI peer rejected preparation"), (arm,i))
            for index,event in enumerate(events):
                for name in ("version","token"):
                    require(event[name+"_now"] == first[name+"_before"]+index, (arm,i,name))
        result[arm] = {}
        for folder in sorted((lane/"output").glob("AMR_chk_*.collection")):
            state = checkpoint(folder,binary)
            step = int(state["meta"]["step"])
            require(step not in result[arm], (arm,step))
            result[arm][step] = state
        require(sorted(result[arm]) == ([8,12] if resumed else [0,4,8,12]), arm)
    require(selected["control"] == selected["fault"] == (0,4,0,0), selected)
    initial = result["control"][0]["totals"]
    for arm, checkpoints in result.items():
        for step, state in checkpoints.items():
            require(state["owners"][selected["control"]] == (1 if step==0 else 0), (arm,step,"owner"))
            for name, x in state["totals"].items():
                y = initial[name]
                require(np.all(abs(x-y) <= 2e-11 + 2e-12*np.maximum(abs(x),abs(y))), (arm,step,name))
    return result

def compare(a,b,where):
    require(a["identity"] == b["identity"] and a["owners"] == b["owners"], where)
    keys = set(a["meta"]) - {"configuration","run"}
    require(set(a["meta"]) == set(b["meta"]) and all(a["meta"][k] == b["meta"][k] for k in keys), where)

def within(results):
    count = 0
    for step in (0,4,8,12):
        arms = [k for k in ARMS if step in results[k]]
        for left,right in itertools.combinations(arms,2):
            compare(results[left][step],results[right][step],(left,right,step))
            count += 1
    return count

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output",type=Path)
    parser.add_argument("--placement",choices=["single","dual"],required=True)
    parser.add_argument("--single-reference",type=Path)
    args=parser.parse_args()
    result = inspect(args.output.resolve(),args.placement)
    print(f"Passed {within(result)} within-placement checkpoint comparisons")
    if args.single_reference:
        reference=inspect(args.single_reference.resolve(),"single")
        within(reference)
        for arm in ARMS:
            for step,state in result[arm].items():
                compare(state,reference[arm][step],(arm,step))
        print("Passed all 12 checkpoint comparisons against the single-node reference")
