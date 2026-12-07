"""Compare curved CPU MPI hydrodynamics with the single-rank production path."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

import h5py
import numpy as np

from test_mpi_amr import checkpoints, compare, published_shards, state
from test_mpi_fixed_grid import parameters, verify_backend_identity


def remote_coarse_fine_faces(checkpoint, dimension):
    """Count coarse/fine neighbours on different shards in logical cell space."""
    _, shards = published_shards(checkpoint)
    assert len(shards) == 2
    ownership = {}
    for rank, shard in enumerate(shards):
        with h5py.File(shard) as data:
            axes = [data[f"Blocks/logical_x{d + 1}"][:] for d in range(dimension)]
            for level, *coords in zip(data["Blocks/level"][:], *axes):
                key = (int(level), tuple(map(int, coords)))
                assert key not in ownership
                ownership[key] = rank
    count = 0
    for (level, cell), rank in ownership.items():
        if level == 0:
            continue
        for axis in range(dimension):
            adjacent = list(cell)
            adjacent[axis] += 1 if cell[axis] % 2 else -1
            coarse = (level - 1, tuple(i // 2 for i in adjacent))
            if coarse in ownership and rank != ownership[coarse]:
                count += 1
    return count


def metrics(validator, snapshot, par, geometry):
    shards = published_shards(snapshot)[1] if snapshot.is_dir() else [snapshot]
    totals = []
    for shard in shards:
        output = subprocess.check_output([validator, "--metrics", shard, "--parameters", par], text=True)
        item = json.loads(next(line for line in output.splitlines() if line.startswith("{")))
        assert item["geometry"] == geometry and item["measure"] == "physical_cell_volume"
        totals.append(np.array([item["mass"], item["energy"], *item["rhoX"]], dtype=np.longdouble))
    return np.sum(totals, axis=0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, help="Independent serial application (for example an MPI-OFF build)")
    parser.add_argument("--mpiexec", type=Path, required=True)
    parser.add_argument("--validator", type=Path, required=True)
    parser.add_argument("--geometry", choices=("spherical", "cylindrical"), required=True)
    parser.add_argument("--max-level", type=int, choices=range(4), required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    args = parser.parse_args()
    geometry = args.geometry
    dim = 1 if geometry == "spherical" else 2
    # Place the perturbation close enough to the initial rank boundary to
    # move a coarse/fine interface during evolution.
    center = (0.27 if dim == 1 else 0.285) if args.max_level else 0.44
    # Deeper axisymmetric meshes first change their accepted leaf sets after step twelve.
    interval = 32 if dim == 2 and args.max_level >= 2 else 4
    final_step = 3 * interval
    binary = args.binary.resolve()
    baseline = args.baseline.resolve() if args.baseline else binary
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    baseline_digest = digest if binary == baseline else hashlib.sha256(baseline.read_bytes()).hexdigest()
    root = args.evidence.resolve()
    root.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, OMP_NUM_THREADS="1", OMP_DYNAMIC="FALSE", OPENBLAS_NUM_THREADS="1")
    report = dict(state="running", geometry=geometry, dimension=dim, max_level=args.max_level,
                  ranks=2, binary_sha256=digest, baseline_sha256=baseline_digest)

    def save():
        (root / "summary.json").write_text(json.dumps(report, indent=2) + "\n")

    def execute(label, ranks, extra=None):
        lane = root / label
        lane.mkdir()
        values = dict(geometry=geometry, compute_backend="cpu", nblockx1=7, nblockx2=2 if dim == 2 else 0,
                      nblockx3=0, max_blocks=1024 if args.max_level == 3 else 512,
                      x1_min=0., x1_max=1., x2_min=0., x2_max=1., x3_min=0., x3_max=1.,
                      x1l_boundary_type="reflecting", x1r_boundary_type="reflecting",
                      x2l_boundary_type="periodic", x2r_boundary_type="periodic",
                      x3l_boundary_type="periodic", x3r_boundary_type="periodic",
                      solver="HLLC", reconstruct="pcm", time_integrator="RK2", cfl=0.4,
                      eos_type="ideal", gamma=1.4, hll_wave_speed="roe", min_eint=1.e-10,
                      max_eint=1.e21, sml_rho=1.e-12, network_name="none", gas_cv=717.5, v_amplitude=0.,
                      use_burn="false", use_diffusion="false", gravity_type="none",
                      rho0=1., p0=1., amp=0.5, xc=center, yc=0., zc=0.37 if dim == 2 else 0.,
                      width=0.085, pressure_amplitude=0.6, u_amplitude=0.08,
                      w_amplitude=0.05 if dim == 2 else 0.,
                      lrefinemin=0, lrefinemax=args.max_level, regrid_interval=2,
                      refine_var="PRES", refine_threshold=0.05, derefine_threshold=0.01,
                      max_steps=final_step, tmax=100., restart="false", out_dir=lane / "output", base_name="AMR",
                      plt_dt=-1, plt_dstep=interval, chk_dt=-1, chk_dstep=interval,
                      plt_variables="DENS, PRES, VELX, VELY, VELZ, ENER, TEMP, ENUC, SPECIES")
        values.update(extra or {})
        par = lane / "run.par"
        par.write_text(parameters("", values))
        launcher = [str(args.mpiexec), "-n", str(ranks)] if ranks > 1 else []
        executable = baseline if ranks == 1 else binary
        command = [*launcher, str(executable), "Gaussian", str(par)]
        with (lane / "run.log").open("x") as log:
            subprocess.run(command, env=env, cwd=lane, stdout=log, stderr=subprocess.STDOUT,
                           check=True, timeout=600)
        verify_backend_identity(lane / "output", "cpu", baseline_digest if ranks == 1 else digest)
        return checkpoints(lane / "output")

    save()
    try:
        reference = execute("serial", 1)
        distributed = execute("distributed", 2)
        assert len(reference) == len(distributed) == 4
        comparisons = []
        for a, b in zip(reference, distributed):
            serial_state, mpi_state = state(a), state(b)
            result = compare(serial_state, mpi_state)
            result["fields_bitwise_equal"] = all(
                value.tobytes() == mpi_state["fields"][name].tobytes()
                for name, value in serial_state["fields"].items()
            )
            comparisons.append(result)
        assert [v["step"] for v in comparisons] == [0, interval, 2 * interval, final_step]
        layouts = [tuple(state(b)["keys"]) for b in distributed]
        levels = [max(key[0] for key in layout) for layout in layouts]
        topology_count = len(set(layouts))
        initial = state(distributed[0])["fields"]
        assert np.any(initial["mom_u"])
        if dim == 2:
            assert np.any(initial["mom_w"]), "missing azimuthal motion"
        faces = [remote_coarse_fine_faces(b, dim) for b in distributed]
        assert max(levels) == args.max_level, levels
        assert not args.max_level or max(faces) > 0, faces
        assert not args.max_level or topology_count > 1, "no checkpoint-visible regrid"
        anchor = distributed[2]
        continued = execute("continued", 2, dict(restart="true", restart_file=anchor))
        assert str(anchor) in (root / "continued/run.log").read_text()
        final = compare(state(distributed[-1]), state(continued[-1]), exact=True)
        assert final["step"] == final_step
        report.update(comparisons=comparisons, continuation=final, levels=levels,
                      remote_faces=faces, topology_count=topology_count)
        save()
        reference_totals = [metrics(args.validator, p, root / "serial/run.par", geometry) for p in reference]
        distributed_totals = [metrics(args.validator, p, root / "distributed/run.par", geometry) for p in distributed]
        initial = reference_totals[0]
        limit = 2.e-11 + 2.e-12 * np.abs(initial)
        for ref, actual in zip(reference_totals, distributed_totals):
            assert np.all(np.abs(ref - initial) <= limit), ("serial conservation", ref - initial)
            assert np.all(np.abs(actual - initial) <= limit), ("MPI conservation", actual - initial)
        worst_drift = max(np.max(np.abs(total - initial)) for total in distributed_totals)
        report.update(state="passed", maximum_conservation_drift=float(worst_drift))
    except BaseException as error:
        report.update(state="failed", error=repr(error))
        raise
    finally:
        save()


if __name__ == "__main__":
    main()
