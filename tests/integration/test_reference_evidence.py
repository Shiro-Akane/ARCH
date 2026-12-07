"""A cached serial reference must preserve identity and native numerical bits."""
import copy
import json
from pathlib import Path
import tempfile
import unittest

import numpy as np

from reference_evidence import retained_reference
from test_mpi_amr import compare
from test_mpi_amr_helpers import uniform_state


class ReferenceEvidence(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name) / "cache"
        self.identity = {"problem": "Sedov", "binary_sha256": "a" * 64,
                         "parameters": "exact parameter bytes\n"}
        state = uniform_state(3, (2, 2, 2), True)
        state["clock"] = (2, np.nextafter(.125, 1.), -0.)
        state["fields"]["mom_w"][0, 0] = -0.
        state["fields"]["rho"][1, 2] = np.nextafter(2., 3.)
        state["repairs"][0] = np.uint64(2 ** 63 + 123)
        self.states = [state]
        self.calls = 0

    def produce(self, raw):
        self.calls += 1
        (raw / "native.h5").write_bytes(b"unmodified native evidence fixture")
        (raw / "acceptance.json").write_text('{"state":"passed","scope":"test fixture"}')
        return copy.deepcopy(self.states)

    def test_reuse_preserves_bits_and_calls_producer_once(self):
        first, produced = retained_reference(self.root, self.identity, self.produce)
        second, reused = retained_reference(self.root, self.identity, self.produce)
        self.assertEqual(self.calls, 1)
        self.assertTrue(produced["created"])
        self.assertFalse(reused["created"])
        self.assertEqual(produced["key"], reused["key"])
        for values in (first, second):
            compare(self.states[0], values[0], exact=True)
            self.assertEqual(np.asarray(self.states[0]["clock"][1:]).tobytes(),
                             np.asarray(values[0]["clock"][1:]).tobytes())
        entry = Path(reused["entry"])
        self.assertTrue((entry / "raw.tar.gz").is_file())
        self.assertFalse((entry / "raw").exists())

    def test_parameter_or_binary_change_cannot_reuse(self):
        keys = []
        for identity in (self.identity, {**self.identity, "parameters": "different\n"},
                         {**self.identity, "binary_sha256": "b" * 64}):
            _, record = retained_reference(self.root, identity, self.produce)
            keys.append(record["key"])
        self.assertEqual(len(set(keys)), 3)
        self.assertEqual(self.calls, 3)

    def test_corrupt_array_is_rejected_before_comparison(self):
        _, record = retained_reference(self.root, self.identity, self.produce)
        path = Path(record["entry"]) / "states.npz"
        path.write_bytes(path.read_bytes()[:-1] + b"X")
        with self.assertRaisesRegex(ValueError, "array checksum"):
            retained_reference(self.root, self.identity, self.produce)
        self.assertEqual(self.calls, 1)

    def test_corrupt_native_archive_is_rejected(self):
        _, record = retained_reference(self.root, self.identity, self.produce)
        path = Path(record["entry"]) / "raw.tar.gz"
        path.write_bytes(b"corrupt")
        with self.assertRaisesRegex(ValueError, "native archive checksum"):
            retained_reference(self.root, self.identity, self.produce)

    def test_changed_manifest_identity_is_rejected(self):
        _, record = retained_reference(self.root, self.identity, self.produce)
        path = Path(record["entry"]) / "reference.json"
        manifest = json.loads(path.read_text())
        manifest["identity"]["parameters"] = "wrong"
        path.write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "producer identity"):
            retained_reference(self.root, self.identity, self.produce)

    def test_failed_producer_keeps_diagnostics_without_publishing(self):
        def failed(raw):
            (raw / "failure.log").write_text("preserve this failed run")
            raise RuntimeError("producer failed")
        with self.assertRaisesRegex(RuntimeError, "producer failed"):
            retained_reference(self.root, self.identity, failed)
        directories = list(self.root.iterdir())
        self.assertEqual(len(directories), 1)
        self.assertIn(".partial-", directories[0].name)
        self.assertEqual((directories[0] / "raw/failure.log").read_text(), "preserve this failed run")
        self.assertTrue((directories[0] / "producer-failure.json").is_file())


if __name__ == "__main__":
    unittest.main()
