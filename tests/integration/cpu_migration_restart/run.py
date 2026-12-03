"""Run the four two-rank CPU trajectories on a shared POSIX filesystem with Open MPI."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys

HERE = Path(__file__).resolve().parent

def digest(path):
    with path.open("rb") as fp:
        h = hashlib.sha256()
        for chunk in iter(lambda: fp.read(1 << 20), b""):
            h.update(chunk)
        return h.hexdigest()

def rank_entry(lane, binary):
    launch = json.loads((lane / "launch.json").read_text())
    rank = int(os.environ["OMPI_COMM_WORLD_RANK"])
    if int(os.environ["OMPI_COMM_WORLD_SIZE"]) != 2 or rank not in (0, 1):
        raise RuntimeError("Expected an Open MPI world of two ranks")
    if digest(binary) != launch["binary_sha256"]:
        raise RuntimeError("Executable differs from the launcher")
    env = dict(os.environ, OMP_NUM_THREADS="1", OMP_DYNAMIC="FALSE", OPENBLAS_NUM_THREADS="1",
               CUDA_VISIBLE_DEVICES="", ARCH_MPI_EXPERIMENT=launch["mode"], ARCH_MPI_EXPERIMENT_TRACE_DIR=str(lane))
    record = dict(host=socket.gethostname(), pid=os.getpid(), rank=rank,
                  local_rank=int(env["OMPI_COMM_WORLD_LOCAL_RANK"]), local_size=int(env["OMPI_COMM_WORLD_LOCAL_SIZE"]),
                  binary_sha256=launch["binary_sha256"], parameter_sha256=digest(lane/"run.par"))
    with (lane/f"rank-{rank}.json").open("x") as f:
        json.dump(record, f)
    with (lane/f"rank-{rank}.log").open("x") as f:
        os.dup2(f.fileno(), 1)
        os.dup2(f.fileno(), 2)
    os.execve(binary, [str(binary), "Sedov", str(lane/"run.par")], env)

def run(binary, out, mpi):
    if not mpi:
        raise ValueError("Supply the MPI launch command and its placement arguments after --")
    template = (HERE/"sedov.par").read_text()
    out.mkdir(parents=True, exist_ok=False)
    expected = digest(binary)
    for name, mode, parent in (("control", "control", None), ("fault", "inject", None),
                               ("resume-control", "resume", "control"), ("resume-fault", "resume", "fault")):
        lane = out/name
        lane.mkdir()
        params = template.replace("out_dir = output", "out_dir = " + str(lane/"output"))
        if parent:
            ck = out/parent/"output/AMR_chk_0001.collection"
            if "step 4" not in (ck/"manifest.txt").read_text().splitlines():
                raise RuntimeError("Expected the migrated step-four checkpoint")
            params = params.replace("restart = false", "restart = true") + "\nrestart_file = " + str(ck) + "\n"
        (lane/"run.par").write_text(params)
        (lane/"launch.json").write_text(json.dumps(dict(binary_sha256=expected, mode=mode, mpi=mpi)))
        cmd = mpi + [sys.executable, str(Path(__file__).resolve()), "--rank-entry", str(lane), str(binary)]
        with (lane/"launcher.log").open("x") as log:
            with subprocess.Popen(cmd, cwd=lane, stdout=log, stderr=subprocess.STDOUT, start_new_session=True) as proc:
                try:
                    rc = proc.wait(timeout=600)
                except subprocess.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGTERM)
                    try:
                        proc.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        os.killpg(proc.pid, signal.SIGKILL)
                    raise
        if rc:
            raise RuntimeError(f"{name}: MPI exited {rc}; see {lane}")
        print(name, flush=True)

if __name__ == "__main__":
    if sys.argv[1:2] == ["--rank-entry"]:
        rank_entry(Path(sys.argv[2]), Path(sys.argv[3]))
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("binary", type=Path)
        parser.add_argument("output", type=Path)
        parser.add_argument("mpi", nargs=argparse.REMAINDER)
        args = parser.parse_args()
        run(args.binary.resolve(), args.output.resolve(), args.mpi[1:] if args.mpi[:1] == ["--"] else args.mpi)
