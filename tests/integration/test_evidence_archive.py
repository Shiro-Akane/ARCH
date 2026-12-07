"""Deletion is permitted only after archive integrity and raw stability checks."""
import gzip
import json
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import evidence_archive as archive


class EvidenceArchive(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.case = self.root / "passed-case"
        self.case.mkdir()
        (self.case / "empty").mkdir()
        (self.case / "run.log").write_text("complete\n")
        (self.case / "state.h5").write_bytes(bytes(range(256)) * 8192)

    def test_round_trip_preserves_every_byte_and_empty_directory(self):
        before = archive._snapshot(self.case)
        result = archive.archive_case(self.case, self.root)
        self.assertFalse(self.case.exists())
        manifest = json.loads((self.root / "passed-case.manifest.json").read_text())
        self.assertEqual(manifest["members"], before)
        self.assertEqual(manifest["restored_member"], "passed-case/state.h5")
        self.assertEqual(result["files"], 2)
        with tarfile.open(self.root / result["archive"], "r:gz") as bundle:
            self.assertEqual(bundle.extractfile("passed-case/run.log").read(), b"complete\n")
            self.assertEqual(bundle.extractfile("passed-case/state.h5").read(), bytes(range(256)) * 8192)
            self.assertTrue(bundle.getmember("passed-case/empty").isdir())

    def test_corrupt_gzip_footer_keeps_raw_evidence(self):
        verify = archive._verify_archive
        def corrupt(path, *args):
            with path.open("r+b") as stream:
                stream.seek(-8, 2)
                old = stream.read(1)
                stream.seek(-1, 1)
                stream.write(bytes([old[0] ^ 1]))
            return verify(path, *args)
        with patch.object(archive, "_verify_archive", side_effect=corrupt):
            with self.assertRaises(gzip.BadGzipFile):
                archive.archive_case(self.case, self.root)
        self.assertTrue((self.case / "state.h5").is_file())
        self.assertFalse((self.root / "passed-case.manifest.json").exists())

    def test_new_file_before_cleanup_keeps_raw_evidence(self):
        verify = archive._verify_archive
        def changed(*args):
            result = verify(*args)
            (self.case / "late-result.txt").write_text("must preserve")
            return result
        with patch.object(archive, "_verify_archive", side_effect=changed):
            with self.assertRaisesRegex(ValueError, "changed during archival"):
                archive.archive_case(self.case, self.root)
        self.assertEqual((self.case / "late-result.txt").read_text(), "must preserve")

    def test_symbolic_link_is_not_followed(self):
        outside = self.root / "outside.txt"
        outside.write_text("untouched")
        (self.case / "link").symlink_to(outside)
        with self.assertRaisesRegex(ValueError, "symbolic link"):
            archive.archive_case(self.case, self.root)
        self.assertEqual(outside.read_text(), "untouched")
        self.assertTrue(self.case.is_dir())

    def test_ancestor_cannot_be_cleaned(self):
        with self.assertRaisesRegex(ValueError, "direct child"):
            archive.archive_case(self.root, self.root)
        self.assertTrue(self.case.is_dir())

    def test_existing_archive_is_not_overwritten(self):
        saved = self.root / "passed-case.tar.gz"
        saved.write_bytes(b"older evidence")
        with self.assertRaises(FileExistsError):
            archive.archive_case(self.case, self.root)
        self.assertEqual(saved.read_bytes(), b"older evidence")
        self.assertTrue(self.case.is_dir())


if __name__ == "__main__":
    unittest.main()
