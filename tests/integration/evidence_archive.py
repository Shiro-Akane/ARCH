"""Lossless per-case retention after scientific checks have completed."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import tarfile
import tempfile


def _digest(stream):
    digest = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b""):
        digest.update(chunk)
    return digest.hexdigest()


def _snapshot(case_dir):
    records = {}
    for path in [case_dir, *sorted(case_dir.rglob("*"))]:
        if path.is_symlink():
            raise ValueError("evidence contains a symbolic link")
        name = path.relative_to(case_dir.parent).as_posix()
        if path.is_dir():
            records[name] = {"kind": "directory"}
        elif path.is_file():
            with path.open("rb") as stream:
                digest = _digest(stream)
            records[name] = {"kind": "file", "bytes": path.stat().st_size, "sha256": digest}
        else:
            raise ValueError("evidence contains a nonregular entry")
    return records


def _verify_archive(archive, records, evidence_root):
    files = {name: row for name, row in records.items() if row["kind"] == "file"}
    largest = max(files, key=lambda name: files[name]["bytes"])
    seen = set()
    with tarfile.open(archive, "r:gz") as bundle:
        for member in bundle:
            if member.name in seen or member.name not in records:
                raise ValueError("archive has duplicate or unexpected members")
            seen.add(member.name)
            expected = records[member.name]
            if expected["kind"] == "directory":
                if not member.isdir():
                    raise ValueError("archive directory type differs")
                continue
            if not member.isfile() or member.size != expected["bytes"]:
                raise ValueError("archive file type or length differs")
            with bundle.extractfile(member) as stream:
                if _digest(stream) != expected["sha256"]:
                    raise ValueError("archive member checksum differs")
        if seen != set(records):
            raise ValueError("archive member set is incomplete")
        # Restore one real file, without using archive paths as extraction targets.
        with tempfile.TemporaryDirectory(prefix="archive-readback-", dir=evidence_root) as restored:
            target = Path(restored) / "largest.bin"
            with bundle.extractfile(largest) as source, target.open("xb") as output:
                shutil.copyfileobj(source, output)
            with target.open("rb") as stream:
                if target.stat().st_size != files[largest]["bytes"] or _digest(stream) != files[largest]["sha256"]:
                    raise ValueError("physical restore checksum differs")
        # Consume the gzip trailer too; tar end markers alone do not validate it.
        while bundle.fileobj.read(1024 * 1024):
            pass
    return largest


def archive_case(case_dir, evidence_root):
    """Archive, read back every member, restore, then remove only verified raw duplicates.

    Call only after the caller's acceptance checks pass and are saved in the case.
    MPI cases include fields, conservation, identity, publication and restart;
    serial reference producers retain their separate trajectory checks.
    An exception before cleanup retains the raw case and any partial archive.
    """
    case_dir, evidence_root = Path(case_dir), Path(evidence_root)
    if case_dir.is_symlink() or evidence_root.is_symlink():
        raise ValueError("archive roots cannot be symbolic links")
    case_dir, evidence_root = case_dir.resolve(strict=True), evidence_root.resolve(strict=True)
    if case_dir.parent != evidence_root or not case_dir.is_dir():
        raise ValueError("case must be one direct child of its evidence directory")
    archive = evidence_root / (case_dir.name + ".tar.gz")
    partial = evidence_root / (case_dir.name + ".tar.gz.partial")
    manifest = evidence_root / (case_dir.name + ".manifest.json")
    if any(path.exists() for path in (archive, partial, manifest)):
        raise FileExistsError("case archive already exists")
    records = _snapshot(case_dir)
    if not any(row["kind"] == "file" for row in records.values()):
        raise ValueError("case has no regular evidence files")
    with tarfile.open(partial, "x:gz", compresslevel=1) as bundle:
        for name in records:
            bundle.add(evidence_root / name, arcname=name, recursive=False)
    restored = _verify_archive(partial, records, evidence_root)
    # Recheck all raw bytes and names immediately before removing duplicates.
    if case_dir.parent != evidence_root or _snapshot(case_dir) != records:
        raise ValueError("raw evidence changed during archival")
    with partial.open("rb") as stream:
        checksum = _digest(stream)
        os.fsync(stream.fileno())
    report = {"archive": archive.name, "archive_sha256": checksum,
              "archive_bytes": partial.stat().st_size,
              "files": sum(row["kind"] == "file" for row in records.values()),
              "raw_bytes": sum(row.get("bytes", 0) for row in records.values()),
              "restored_member": restored, "members": records}
    with manifest.open("x") as output:
        json.dump(report, output, indent=2)
        output.write("\n")
        output.flush()
        os.fsync(output.fileno())
    partial.rename(archive)
    if os.name == "posix":
        directory_fd = os.open(evidence_root, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory_fd)
        finally:
            os.close(directory_fd)
    # No repository, older evidence, or caller-supplied ancestor is deleted.
    if case_dir.is_symlink() or case_dir.resolve(strict=True).parent != evidence_root:
        raise ValueError("case path changed before cleanup")
    shutil.rmtree(case_dir)
    return {key: value for key, value in report.items() if key != "members"}
