"""Reuse an identical serial producer while retaining its complete native evidence."""
import hashlib
import json
import os
from pathlib import Path
import tempfile

import numpy as np

from evidence_archive import _digest, archive_case


def _file_hash(path):
    if path.is_symlink() or not path.is_file():
        raise ValueError("reference artifact is not a regular file")
    with path.open("rb") as stream:
        return _digest(stream)


def _write_states(path, states):
    if not states:
        raise ValueError("reference producer returned no checkpoints")
    arrays = {}
    fields = list(states[0]["fields"])
    for index, state in enumerate(states):
        if list(state["fields"]) != fields:
            raise ValueError("reference checkpoint field layout changed")
        prefix = f"s{index}_"
        arrays[prefix + "keys"] = np.asarray(state["keys"], dtype=np.int64)
        arrays[prefix + "clock"] = np.asarray(state["clock"][1:], dtype=np.float64)
        arrays[prefix + "step"] = np.asarray(state["clock"][0], dtype=np.int64)
        arrays[prefix + "dimension"] = np.asarray(state["dimension"], dtype=np.int64)
        arrays[prefix + "repairs"] = np.asarray(state["repairs"])
        for field_index, name in enumerate(fields):
            arrays[prefix + f"f{field_index}"] = state["fields"][name]
    if any(value.dtype.hasobject for value in arrays.values()):
        raise ValueError("reference arrays cannot contain Python objects")
    with path.open("xb") as stream:
        np.savez_compressed(stream, **arrays)
        stream.flush()
        os.fsync(stream.fileno())
    return {"checkpoints": len(states), "fields": fields,
            "arrays": {name: {"dtype": value.dtype.str, "shape": list(value.shape)}
                       for name, value in arrays.items()}}


def _read_states(path, layout):
    states = []
    with np.load(path, allow_pickle=False) as saved:
        if set(saved.files) != set(layout["arrays"]):
            raise ValueError("reference array member set differs")
        arrays = {}
        for name, expected in layout["arrays"].items():
            value = saved[name]
            if value.dtype.str != expected["dtype"] or list(value.shape) != expected["shape"]:
                raise ValueError("reference array dtype or shape differs")
            if not np.all(np.isfinite(value)):
                raise ValueError("reference array contains a nonfinite value")
            arrays[name] = value
        for index in range(layout["checkpoints"]):
            prefix = f"s{index}_"
            clock = arrays[prefix + "clock"]
            states.append({
                "keys": [tuple(row) for row in arrays[prefix + "keys"].tolist()],
                "clock": (int(arrays[prefix + "step"]), float(clock[0]), float(clock[1])),
                "dimension": int(arrays[prefix + "dimension"]),
                "repairs": arrays[prefix + "repairs"],
                "fields": {name: arrays[prefix + f"f{i}"] for i, name in enumerate(layout["fields"])}})
    return states


def retained_reference(cache_root, identity, produce):
    """Verify a completed cache entry, or publish one successful serial producer.

    The caller validates its ordinary reference trajectory before returning states.
    Failed or interrupted producers retain their provisional evidence directories.
    """
    identity = {**identity, "format": "arch-mpi-reference-1"}
    canonical = json.dumps(identity, sort_keys=True, separators=(",", ":"))
    key = hashlib.sha256(canonical.encode()).hexdigest()
    cache_root = Path(cache_root)
    if cache_root.is_symlink():
        raise ValueError("reference cache cannot be a symbolic link")
    cache_root.mkdir(parents=True, exist_ok=True)
    cache_root = cache_root.resolve(strict=True)
    entry = cache_root / key
    created = False
    if not entry.exists():
        work = Path(tempfile.mkdtemp(prefix=key + ".partial-", dir=cache_root))
        raw = work / "raw"
        raw.mkdir()
        try:
            states = produce(raw)
            layout = _write_states(work / "states.npz", states)
            restored = _read_states(work / "states.npz", layout)
            for original, saved in zip(states, restored):
                if (original["keys"] != saved["keys"] or original["dimension"] != saved["dimension"]
                        or original["clock"][0] != saved["clock"][0]
                        or np.asarray(original["clock"][1:], dtype=np.float64).tobytes()
                        != np.asarray(saved["clock"][1:], dtype=np.float64).tobytes()):
                    raise ValueError("reference metadata changed during retention")
                for name in original["fields"]:
                    left, right = original["fields"][name], saved["fields"][name]
                    if left.dtype != right.dtype or left.shape != right.shape or left.tobytes() != right.tobytes():
                        raise ValueError("reference field bits changed during retention")
                if original["repairs"].tobytes() != saved["repairs"].tobytes():
                    raise ValueError("reference repair bits changed during retention")
            retention = archive_case(raw, work)
            manifest = {"state": "complete", "identity": identity, "key": key,
                        "layout": layout, "arrays_sha256": _file_hash(work / "states.npz"),
                        "retention": retention}
            with (work / "reference.json").open("x") as stream:
                json.dump(manifest, stream, indent=2)
                stream.write("\n")
                stream.flush()
                os.fsync(stream.fileno())
            work.rename(entry)
            if os.name == "posix":
                directory_fd = os.open(cache_root, os.O_RDONLY | os.O_DIRECTORY)
                try:
                    os.fsync(directory_fd)
                finally:
                    os.close(directory_fd)
            created = True
        except BaseException as error:
            if work.exists():
                (work / "producer-failure.json").write_text(json.dumps({"error": str(error)}, indent=2) + "\n")
            raise
    if entry.is_symlink() or not entry.is_dir() or entry.resolve().parent != cache_root:
        raise ValueError("reference entry is outside its cache")
    manifest_path = entry / "reference.json"
    manifest_sha = _file_hash(manifest_path)
    manifest = json.loads(manifest_path.read_text())
    if manifest["state"] != "complete" or manifest["identity"] != identity or manifest["key"] != key:
        raise ValueError("reference producer identity differs")
    retention = manifest["retention"]
    if retention["archive"] != "raw.tar.gz" or _file_hash(entry / "raw.tar.gz") != retention["archive_sha256"]:
        raise ValueError("reference native archive checksum differs")
    if _file_hash(entry / "states.npz") != manifest["arrays_sha256"]:
        raise ValueError("reference array checksum differs")
    states = _read_states(entry / "states.npz", manifest["layout"])
    descriptor = {"key": key, "entry": str(entry), "created": created,
                  "manifest_sha256": manifest_sha, "arrays_sha256": manifest["arrays_sha256"],
                  "native_archive_sha256": retention["archive_sha256"]}
    return states, descriptor
