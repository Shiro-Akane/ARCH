#!/usr/bin/env python3
"""Check planar and octant Sedov blasts and a reactive helium flow on Cartesian AMR.

For the uniform control apply validation/amr/B1InitialSampling.patch only in a
separate checkout of the same revision and build its CPU target.
Use fresh directories. Analyze reads the retained outputs without rerunning ARCH.

  python validation/amr/replay_amr_controls.py run --backend cpu --reference-root /tmp/b1 --output-root /tmp/amr-checks
  python validation/amr/replay_amr_controls.py run --backend cuda --output-root /tmp/amr-checks
  python validation/amr/replay_amr_controls.py analyze --output-root /tmp/amr-checks > report.json
"""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import platform
from itertools import product
import sys
import time
from datetime import datetime, timezone

import h5py
import numpy as np


TIMES = {"B1ref": 0.004, "B1": 0.004, "B2": 0.002, "B3": 4e-10}
# Hydro RK3 2D/3D in validation/amr/gpu_cases.json and the network
# reduction budget in validation/burn/replay_first_law.py.
BUDGET = {"B1": (1e-8, 1e-11), "B2": (2e-8, 2e-11), "B3": (2e-8, 1e-12)}


def balance_counts(dim, full):
    """Propagate required parent splits from each target and its neighbours."""
    # Two roots per axis. The 2D target splits the entire upper-right root
    # twice. The 3D target splits L2 cubes crossing r=2.5 in L2 block units.
    marked = (set(product((2, 3), repeat=2)) if dim == 2 else
              {p for p in product(range(8), repeat=3)
               if sum(x*x for x in p) < 2.5**2 < sum((x+1)**2 for x in p)})
    offsets = [d for d in product((-1, 0, 1), repeat=dim) if full or sum(map(abs, d)) <= 1]
    children = 2**dim
    counts = [children * len(marked)]
    for level in reversed(range(1, dim)):
        parents = {tuple((x+d)//2 for x, d in zip(p, offset))
                   for p in marked for offset in offsets
                   if all(0 <= x+d < 2**(level+1) for x, d in zip(p, offset))}
        counts.append(children * len(parents) - len(marked))
        marked = parents
    counts.append(children - len(marked))
    return counts[::-1]


def recipe(name):
    overrides = dict(plt_dt=repr(TIMES[name]), lrefinemax=3 if name == "B1" else 2)
    if name == "B1ref":
        # Same spacing as 4 x 4 root blocks refined three times.
        overrides.update(nblockx1=32, nblockx2=32, lrefinemax=0)
    if name == "B2":
        overrides.update(max_blocks=128, center_x=0, center_y=0, center_z=0,
                         plt_variables="DENS, PRES, VELX, VELY, VELZ, ENER")
        for axis in (1, 2, 3):
            overrides[f"nblockx{axis}"] = 2
            overrides[f"x{axis}_max"] = 0.5
            for side in "lr":
                overrides[f"x{axis}{side}_boundary_type"] = "reflecting"
    if name == "B3":
        overrides.update(noiseAmplitude=0.08, enucDtFactor=0.05)
    return dict(id=name, problem="CellularDet" if name == "B3" else "Sedov",
                input=("simulation/Cellular/CellularFlash2D.par" if name == "B3"
                       else "simulation/Sedov/Sedov.par"),
                plan_policy=(dict(eos="helmholtz", network="aprox19") if name == "B3"
                             else dict(eos="ideal", network="none")),
                overrides={k: str(v) for k, v in overrides.items()}, timeout_seconds=7200)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def evidence(directory, args, name, backend, provenance, runtime):
    index = directory / "record.json"
    case = recipe(name)
    if args.action == "run":
        runtime.require_empty_output_root(directory)
        root = args.reference_root if name == "B1ref" else args.source_root
        require(root is not None, "build the separate parent-sampled B1 control first")
        root = root.resolve()
        build = root / f"build-{backend}"
        arch = build / "bin/ARCH"
        os.environ["ARCH_BOUNDARY_FLUX_DIAGNOSTICS"] = "1"

        def observe():
            return provenance.capture_focused(artifacts={"ARCH": arch}, source_root=root,
                                              build_dir=build)

        script = provenance.file_identity(Path(__file__).resolve())
        identity = observe()
        inputs = runtime.runtime_case_inputs([case], root)
        start = time.monotonic()
        lane = runtime.run_arch_terminal_lane(arch, root, case, backend,
                                              TIMES[name], args.output_root)
        elapsed = time.monotonic() - start
        provenance.require_unchanged(identity, observe())
        require(inputs == runtime.runtime_case_inputs([case], root), "inputs changed")
        require(script == provenance.file_identity(Path(__file__).resolve()), "recipe changed")
        cpuinfo = Path("/proc/cpuinfo").read_text().splitlines()
        cpu = next(line.split(":", 1)[1].strip() for line in cpuinfo if line.startswith("model name"))
        record = dict(case=case, identity=identity, inputs=inputs, cpu=cpu, system=platform.platform(),
                      script=script, completed_utc=datetime.now(timezone.utc).isoformat(),
                      python=platform.python_version(), numpy=np.__version__, h5py=h5py.__version__,
                      exit_code=0, elapsed_seconds=elapsed, lane=lane, boundary_flux_diagnostics=1,
                      sha256={p.name: provenance.sha256(p) for p in sorted(directory.iterdir())
                              if p.is_file()})
        index.write_text(json.dumps(record, default=str, indent=2, allow_nan=False) + "\n")
    record = json.loads(index.read_text())
    lane = record["lane"]
    require(record["case"] == case and lane["backend"] == backend and
            lane["terminal_time"] == TIMES[name] and record["exit_code"] == 0,
            f"mismatched experiment: {index}")
    require(set(record["sha256"]) == {p.name for p in directory.iterdir()
                                      if p.is_file() and p != index}, "output file set changed")
    for filename, digest in record["sha256"].items():
        require(digest == provenance.sha256(directory / filename), f"changed output: {filename}")
    # An unchanged checkout alone would also accept a stale executable.
    manifest = None
    for plot in directory.glob("*_plt_*.h5"):
        with h5py.File(plot) as h5:
            identity = h5["SourceIdentity"]
            attrs = identity.attrs
            blob = identity["source_manifest_record"][()]
            require(attrs["binary_sha256"] == record["identity"]["artifacts"]["ARCH"]["sha256"]
                    and attrs["raw_config_sha256"] == lane["parameter_sha256"]
                    and attrs["resolved_backend"] == backend
                    and attrs["source_manifest_sha256"] == hashlib.sha256(blob).hexdigest()
                    and manifest in (None, blob), f"unexpected PLT identity: {plot}")
            manifest = blob
    require(manifest is not None, "no PLT identity")
    files = dict(line.split("\t") for line in manifest.decode().splitlines()[1:])
    if args.action == "run":
        for path, digest in files.items():
            require(provenance.sha256(root / path) == digest, f"stale build: {path}")
    # Host and CUDA have different generated translation units.
    return record, {k: v for k, v in files.items() if not k.startswith("build-")}


def integral(field, volume):
    return np.sum(field * volume, axis=-1, dtype=np.longdouble)


def snapshot(directory, name, endpoint, steps, nuclear):
    """Use CHK conserved quantities and independent PLT measures on the same leaves."""
    def select(kind):
        files = sorted(directory.glob(f"*_{kind}_*.h5"))
        require(len(files) == 2, f"expected initial and terminal {kind} in {directory}")
        return files[endpoint]

    dim = 3 if name == "B2" else 2
    with h5py.File(select("plt")) as plot, h5py.File(select("chk")) as chk:
        for handle in (plot, chk):
            require(handle.attrs["time"] == endpoint * TIMES[name] and handle.attrs["dim"] == dim
                    and handle.attrs["geometry"] == "cartesian", f"invalid endpoint: {handle.filename}")
        require(chk.attrs["step"] == endpoint * steps, "step mismatch")
        level = plot["Grid/level"][:]
        np.testing.assert_array_equal(level, chk["Blocks/level"][:])
        for axis in range(1, dim + 1):
            key = f"logical_x{axis}"
            np.testing.assert_array_equal(plot[f"NativeGrid/{key}"][:], chk[f"Blocks/{key}"][:])
        shape = plot["Data/DENS"].shape
        require(shape == (len(level),) + (16,) * dim, f"unexpected block shape: {shape}")
        xyz = np.array([plot[f"Grid/{x}"][:] for x in "xyz"[:dim]])
        volume = plot["NativeGrid/cell_measure"][:]
        spacing = {"B1ref": 1/512, "B1": 1/64, "B2": 1/64, "B3": 1}[name]
        width = np.repeat(spacing / np.exp2(level.astype(float)), 16**dim)
        np.testing.assert_array_equal(volume, width**dim)
        require(volume.sum() == {"B1": 1, "B1ref": 1, "B2": 0.125, "B3": 2048}[name],
                "unexpected domain measure")
        fields = {key: plot[f"Data/{key}"][:].ravel()
                  for key in ("DENS", "PRES", "ENER", "VELX", "VELY", "VELZ")[:3+dim]}
        for key, raw in (("DENS", "rho"), ("ENER", "eng")):
            np.testing.assert_array_equal(fields[key], chk[f"Data/{raw}"][:].ravel())
        require(all(np.isfinite(f).all() for f in (*fields.values(), xyz)) and
                all(np.min(fields[k]) > 0 for k in ("DENS", "PRES", "ENER")), "invalid state")
        stats = dict(level_counts=np.bincount(level.astype(int)).tolist(), block_shape=shape[1:],
                     leaf_count=len(level), cells=volume.size, dx_min=float(width.min()),
                     mass=integral(fields["DENS"], volume), energy=integral(fields["ENER"], volume))
        for key in ("mom_u", "mom_v", "mom_w"):
            fields[key] = chk[f"Data/{key}"][:].ravel()
            require(np.isfinite(fields[key]).all(), f"invalid conserved {key}")
        if name == "B2":
            stats["momentum"] = [integral(fields["mom_"+v], volume) for v in "uvw"]
        if name == "B3":
            require(chk.attrs["active_network"] == "aprox19" and chk.attrs["burn_enabled"],
                    "expected active aprox19")
            for key in ("A", "Z"):
                np.testing.assert_array_equal(chk[f"Species/{key}"][:], nuclear["arrays"][key+"ION"])
            names = [s.decode().lower() for s in chk["Species/name"][:]]
            x = chk["Data/X"][:].reshape(19, -1)
            partial = chk["Data/rhoX"][:].reshape(19, -1)
            np.testing.assert_allclose(partial / fields["DENS"], x, rtol=0, atol=1e-12)
            error = np.max(abs(x.sum(axis=0) - 1))
            require(error <= 1e-12 and x.min() >= 0 and len(set(names)) == 19, "bad composition")
            stats.update(species_mass=dict(zip(names, integral(partial, volume))),
                         species_sum_max=error, nuclear_power=integral(
                             chk["Data/enuc_rate"][:].ravel() * fields["DENS"], volume))
            fields.update(X=x, rhoX=partial, enuc_rate=chk["Data/enuc_rate"][:].ravel())
        repairs = chk["state_repairs"][:]
        if endpoint:
            ledger = dict(line.split("=", 1) for line in
                          (directory/"state_repairs.txt").read_text().splitlines() if "=" in line)
            for key, index in (("events", 0), ("mass_signed", 2), ("energy_signed", 7)):
                require(float(ledger[key]) == repairs[index], f"repair ledger mismatch: {key}")
        return stats, repairs, fields, xyz, width, volume


def balance(directory, name, first, last, repairs, nuclear):
    with (directory / "boundary_fluxes.tsv").open() as stream:
        rows = csv.DictReader((line for line in stream if not line.startswith("#")), delimiter="\t")
        total, = [row for row in rows if row["operator"] == "total"]
    require(float(total["time"]) == TIMES[name], "boundary ledger endpoint mismatch")
    dm = last["mass"] - first["mass"]
    de = last["energy"] - first["energy"]
    mass_error = dm + float(total["mass"]) - repairs[2]
    energy_error = de + float(total["energy"]) - repairs[7]
    result = dict(delta_mass=dm, delta_energy=de, outgoing_mass=float(total["mass"]),
                  outgoing_energy=float(total["energy"]), mass_repair=repairs[2],
                  energy_repair=repairs[7], events=repairs[0])
    if name in ("B2", "B3"):
        require(abs(dm)/first["mass"] <= 1e-13, "closed-box mass changed")
    if name == "B2":
        require(abs(de)/first["energy"] <= 1e-12, "closed-box energy changed")
    if name == "B3":
        # The closed box permits a direct inventory check. Apply any measured
        # outgoing flux and signed corrections separately in the source budget.
        names = list(first["species_mass"])
        require(names == list(last["species_mass"]), "species order changed")
        delta = np.array([last["species_mass"][k] - first["species_mass"][k] for k in names])
        transmuted = delta + [float(total["species_"+k]) for k in names] - repairs[10::2]
        weights = nuclear["burn_energy_weights"]
        release = nuclear["burn_energy_conversion"] * np.sum(
            transmuted / nuclear["arrays"]["AION"] * weights)
        require(release > 0 and delta[names.index("he4")] < 0 < delta[names.index("c12")],
                "no helium burning")
        energy_error -= release
        # Check both the raw closed-box budget and the corrected ledger.
        require(abs(de-release)/first["energy"] <= 1e-12, "closed-box first law failed")
        result.update(delta_species_mass=dict(zip(names, delta)), gross_mass_change=abs(delta).sum(),
                      species_mass_residual=abs(delta.sum()-dm)/abs(delta).sum(),
                      nuclear_release=release, residual_over_release=abs(energy_error)/release,
                      convention=nuclear["burn_energy_basis"], data_sha256=nuclear["data_sha256"],
                      constants_sha256=nuclear["conversion_sha256"])
    result.update(mass_residual=abs(mass_error)/first["mass"],
                  energy_residual_over_initial=abs(energy_error)/first["energy"])
    require(result["mass_residual"] <= 1e-13 and result["energy_residual_over_initial"] <= 1e-12,
            f"{name} conservation: {result}")
    return result


def initial_deposit(fields, xy, width):
    """Expand actual leaf averages to L3. Check every fine cell, not just totals."""
    h = 1/512
    ix, iy = np.rint((xy - width/2) / h).astype(int)
    state = np.full((512, 512), np.nan)
    for stride in (1, 2, 4, 8):
        use = width == stride*h
        for i, j in product(range(stride), repeat=2):
            state[iy[use]+j, ix[use]+i] = fields["ENER"][use]
    require(np.isfinite(state).all() and (fields["DENS"] == 1).all()
            and not fields["VELX"].any() and not fields["VELY"].any(), "invalid initial deposit")
    return state


def restrict_sedov(fields, xyz, volume, stats):
    # Every leaf cell is contained in one common L0 bin. Accumulate extensive
    # quantities before dividing by the covered measure, including mixed bins.
    x, y = xyz
    bins = np.floor(64*x).astype(int) + 64*np.floor(64*y).astype(int)
    covered = np.bincount(bins, volume, minlength=64**2)
    np.testing.assert_array_equal(covered, np.full(64**2, 1/64**2))
    p = fields["PRES"]
    stats["pressure_radius"] = integral(np.hypot(x-.5, y-.5) * p, volume) / integral(p, volume)
    # Sample density peaks on the nearest +x row and on the x=y ray.
    dx, dy = x-.5, y-.5
    for label, ray in (("axis", dy == np.sqrt(volume)/2), ("diagonal", dx == dy)):
        cells = np.flatnonzero((dx > 0) & ray)
        peak = cells[np.argmax(fields["DENS"][cells])]
        stats[label+"_density_peak_radius"] = np.hypot(dx[peak], dy[peak])
    return {k: np.bincount(bins, fields[k]*volume) / covered for k in ("DENS", "ENER")}


def difference(a, b, budget, label):
    rtol, atol = budget
    delta = abs(a-b)
    scale = np.maximum(abs(a), abs(b))
    relative = np.divide(delta, scale, out=np.zeros_like(delta), where=scale > 0)
    # Match the field-wide norm of the project checkpoint comparator. Keep
    # pointwise diagnostics too, including signed velocities close to zero.
    peak = scale.max()
    require(delta.max() <= atol + rtol*peak, f"field norm failed: {label}")
    worst = relative.argmax()
    return dict(max_abs=delta.max(), max_rel=relative.max(), field_peak=peak,
                max_field_normalized=delta.max()/peak if peak else 0.,
                abs_at_max_rel=delta.flat[worst], scale_at_max_rel=scale.flat[worst],
                outside_pointwise=int(np.count_nonzero(delta > atol + rtol*scale)),
                max_scaled=(delta/np.maximum(1., scale)).max())


def octant(fields, xyz, width, volume, momentum):
    velocity = [fields["VEL"+x] for x in "XYZ"]
    momentum = np.array(momentum)
    weighted = integral(xyz * fields["PRES"], volume)
    centroid = weighted / integral(fields["PRES"], volume)
    profiles, permutations = {}, {}
    for axis, label in enumerate("xyz"):
        # The first transverse cell at each level touches both reflecting
        # walls. Retain values across each change of spacing, without resampling.
        line = np.flatnonzero(np.all(np.delete(xyz, axis, axis=0) == width/2, axis=0))
        line = line[np.argsort(xyz[axis, line])]
        require(line.size > 0 and width[line].min() < width[line].max(), "missing wall transitions")
        profiles[label] = {k: v[line].tolist() for k, v in
                           dict(position=xyz[axis], dx=width, density=fields["DENS"],
                                pressure=fields["PRES"], normal_velocity=velocity[axis]).items()}
    order = np.lexsort(xyz)
    for i, j in ((0, 1), (0, 2), (1, 2)):
        perm = [0, 1, 2]
        perm[i], perm[j] = j, i
        swapped = np.lexsort(xyz[perm])
        np.testing.assert_array_equal(xyz[:, order], xyz[perm][:, swapped])
        key = "xyz"[i] + "xyz"[j]
        mapping = {}
        for components in (("VELX", "VELY", "VELZ"), ("mom_u", "mom_v", "mom_w")):
            mapping.update({key: components[perm[n]] for n, key in enumerate(components)})
        permutations[key] = {k: difference(v[order], fields[mapping.get(k, k)][swapped],
                                           BUDGET["B2"], key+" "+k) for k, v in fields.items()}
    return dict(momentum_spread=np.ptp(momentum)/abs(momentum.mean()),
                centroid=centroid.tolist(), centroid_spread=np.ptp(centroid)/abs(centroid.mean()),
                profiles=profiles, local_permutations=permutations)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=("run", "analyze"))
    parser.add_argument("--source-root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--reference-root", type=Path, help="isolated B1 control checkout")
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--backend", choices=("cpu", "cuda", "both"), default="both")
    parser.add_argument("--cases", choices=TIMES, nargs="+", default=list(TIMES))
    args = parser.parse_args()
    args.source_root = args.source_root.resolve()
    args.output_root = args.output_root.resolve()
    sys.path[:0] = [str(args.source_root/"tools"), str(args.source_root/"validation/network")]
    import validate_backend_results as runtime
    import validation_provenance as provenance
    from nse_reference import burn_energy_data

    nuclear = burn_energy_data("aprox19") if "B3" in args.cases else None
    backends = ("cpu", "cuda") if args.backend == "both" else (args.backend,)
    results = {}
    reference = None
    source = None
    manifests = {}
    for name in TIMES:
        if name not in args.cases and not (
                args.action == "analyze" and name == "B1ref" and "B1" in args.cases):
            continue
        if name == "B1ref" and args.action == "run" and args.backend == "cuda":
            continue
        for backend in (("cpu",) if name == "B1ref" else backends):
            directory = args.output_root / name / "scientific" / backend
            label = f"{name}/{backend}"
            print(args.action, label, file=sys.stderr, flush=True)
            record, manifest = evidence(directory, args, name, backend, provenance, runtime)
            revision = record["identity"]["source"]["worktree_sha256"]
            if name != "B1ref":
                require(source in (None, revision) and manifests.setdefault(backend, manifest) == manifest,
                        "different source snapshots")
                source = revision
                if "cpu" in manifests and backend == "cuda":
                    require(manifests["cpu"].items() <= manifest.items(), "backend source drift")
            if name == "B3":
                require(manifest["src/physics/network/aprox19/NetAprox19.h"] == nuclear["data_sha256"]
                        and manifest["src/physics/network/timmes_common/NuclearConstants.h"]
                        == nuclear["conversion_sha256"], "nuclear data changed since the run")
            steps = record["lane"]["steps"]
            first, initial_repairs, initial_fields, x0, widths0, _ = snapshot(
                directory, name, 0, steps, nuclear)
            last, repairs, fields, xyz, width, volume = snapshot(directory, name, 1, steps, nuclear)
            require(all(last["level_counts"]) and len(last["level_counts"]) ==
                    1 + int(recipe(name)["overrides"]["lrefinemax"]), "missing refinement level")
            report = results[label] = dict(record=str(directory/"record.json"), steps=steps,
                                           record_sha256=provenance.sha256(directory/"record.json"),
                                           terminal_time=TIMES[name], initial=first, final=last,
                                           balance=balance(directory, name, first, last,
                                                           repairs-initial_repairs, nuclear))
            if name.startswith("B1"):
                initial = initial_deposit(initial_fields, x0, widths0)
                reduced = restrict_sedov(fields, xyz, volume, last)
                if name == "B1ref":
                    reference = reduced
                    deposit, reference_sources = initial, manifest
                elif reference is not None:
                    np.testing.assert_allclose(initial, deposit, rtol=1.e-13, atol=0, equal_nan=False)
                    changed = {k for k, v in reference_sources.items() if manifest.get(k) != v}
                    extra = manifest.keys() - reference_sources.keys()
                    require(not extra or (backend == "cuda" and all(
                        k.startswith(("src/cuda/", "tests/cuda/")) for k in extra)), "unexpected sources")
                    require(changed == {"simulation/Sedov/Sedov.cpp"}, f"unexpected control: {changed}")
                    l1 = {k: abs(reduced[k]-ref).sum()/abs(ref).sum() for k, ref in reference.items()}
                    require(max(l1.values()) <= 0.025, f"Sedov relative L1: {l1}")
                    report["L1_on_64x64"] = l1
            if name == "B2":
                report["octant"] = octant(fields, xyz, width, volume, last["momentum"])
            if name != "B1ref" and args.backend == "both":
                if backend == "cpu":
                    cpu, coords = fields, xyz
                    cpu_chk = directory / Path(record["lane"]["checkpoint"]).name
                else:
                    np.testing.assert_array_equal(coords, xyz)
                    validator = args.source_root / "build-cpu/arch_cuda_single_level_validation"
                    rtol, atol = BUDGET[name]
                    parity = runtime.compare_hdf5_checkpoints(
                        cpu_chk, directory / Path(record["lane"]["checkpoint"]).name,
                        dict(rtol=rtol, atol=atol), validator,
                        comparison_mode="physical-time", target_time=TIMES[name])
                    require(parity["passed"], f"checkpoint parity: {parity}")
                    report["checkpoint"] = dict(parity, validator_sha256=provenance.sha256(validator))
                    report["against_cpu"] = {k: difference(v, cpu[k], BUDGET[name], label+" "+k)
                                             for k, v in fields.items()}
                    other = results[name+"/cpu"]["final"]
                    report["integral_differences"] = {k: abs(last[k]-other[k])/abs(other[k])
                                                       for k in ("mass", "energy", "nuclear_power")
                                                       if k in last}
    require(results, "B1ref requires CPU")
    results["topology"] = {f"{dim}D": {"face": balance_counts(dim, False),
                                    "moore": balance_counts(dim, True)} for dim in (2, 3)}
    print(json.dumps(results, default=float, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
