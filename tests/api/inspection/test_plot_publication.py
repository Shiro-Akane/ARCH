"""Check a managed Core publication against files reopened after process exit."""
import hashlib
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import uuid


def sha(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def main(binary, case, template):
    exe = Path(binary).resolve()
    text = Path(template).read_text(encoding="utf-8")
    text, count = re.subn(r"^out_dir\s*=.*$", "out_dir = plots", text, flags=re.M)
    assert count == 1
    binary_sha = sha(exe)

    with tempfile.TemporaryDirectory(prefix="arch-publication-") as tmp:
        def run(name, job=None, reject=None):
            work = Path(tmp, name)
            work.mkdir()
            config = work / "input.par"
            config.write_bytes(text.encode("utf-8"))
            env = dict(os.environ, OMP_NUM_THREADS="1")
            env.pop("ARCH_STUDIO_RUN_ID", None)
            if job is not None:
                env["ARCH_STUDIO_RUN_ID"] = job
            # A directory at the final pathname forbids publishing a file there.
            if reject:
                (work / reject).mkdir(parents=True)
            proc = subprocess.run([exe, case, config.name], env=env, cwd=work, timeout=60,
                                  capture_output=True, text=True, errors="replace")
            records = [row.split() for row in proc.stdout.splitlines() if row.startswith("[ARCH-PLT-1] ")]
            assert (proc.returncode == 0) == (reject is None), (proc.stdout[-500:], proc.stderr[-500:])
            if reject:
                assert not records and (work / reject).is_dir()
            assert not list(work.rglob("*.partial-*"))
            return work, config, records

        job = str(uuid.uuid4())
        work, config, records = run("managed", job)
        paths = sorted(path.relative_to(work) for path in (work / "plots").glob("*_plt_*.h5"))
        assert len(paths) >= 2 and len(paths) == len(records)
        previous = -1.0
        for i, row in enumerate(records):
            marker, owner, plot, index, stamp, size, digest, raw, binary_id, effective, name = row
            assert owner == job and uuid.UUID(plot).version == 4 and plot == records[0][2]
            assert owner != plot and int(index) == i
            assert math.isfinite(float(stamp)) and float(stamp) > previous
            previous = float(stamp)
            assert Path(bytes.fromhex(name).decode("utf-8")) == paths[i]
            file = work / paths[i]
            assert file.stat().st_size == int(size) and sha(file) == digest
            assert raw == sha(config) and binary_id == binary_sha
            assert effective == records[0][9] and re.fullmatch("[0-9a-f]{64}", effective)
        for key, value in (("ordinary", None), ("invalid", "bad job")):
            other, _, notices = run(key, value)
            assert not notices and all((other / path).is_file() for path in paths)
        run("rejected", job, paths[0])


if __name__ == "__main__":
    main(*sys.argv[1:])
