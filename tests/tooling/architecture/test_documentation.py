"""Documentation selection and local link validation."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from check_documentation import anchors, check_file, maintained


class DocumentationTests(unittest.TestCase):
    def test_scope_follows_document_ownership(self):
        cases = {
            "README.md": True,
            "docs/development/NewContract.md": True,
            "docs/development/build/Ninja.md": True,
            "src/api/docs/PreviewApi.md": True,
            "studio/README.md": True,
            "validation/README.md": True,
            "AGENTS.md": False,
            ".agents/skills/workflow/SKILL.md": False,
            "docs/histroy/notes.md": False,
            "docs/development/archive/README.md": False,
            "validation/legacy/run.md": False,
        }
        for path, expected in cases.items():
            with self.subTest(path=path):
                self.assertEqual(maintained(path), expected)

    def test_heading_identity_preserves_unicode_and_duplicate_order(self):
        self.assertEqual(anchors("# Build\n## Build\n## 参数 `x1`（单位）\n<a id='explicit'></a>\n"),
                         {"build", "build-1", "参数-x1单位", "explicit"})

    def test_missing_file_and_fragment_are_errors_with_actual_source_path(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "target.md").write_text("# Available\n", encoding="utf-8")
            (root / "README.md").write_text("[ok](target.md#available) [bad](target.md#absent) [gone](gone.md)", encoding="utf-8")
            count, errors = check_file(root, "README.md")
            self.assertEqual(count, 3)
            self.assertEqual(errors, ["README.md: missing heading: target.md#absent",
                                      "README.md: missing destination: gone.md"])

    def test_fenced_examples_external_links_and_encoded_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "target name.md").write_text("# 参数\n", encoding="utf-8")
            (root / "README.md").write_text(
                "[web](https://example.invalid/page)\n```md\n[example](missing.md)\n```\n"
                "[valid](<target%20name.md#%E5%8F%82%E6%95%B0>)\n", encoding="utf-8")
            self.assertEqual(check_file(root, "README.md"), (1, []))

    def test_repository_escape_is_rejected_without_reading_the_target(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "README.md").write_text("[escape](../outside.md)")
            count, errors = check_file(root, "README.md")
            self.assertEqual(count, 0)
            self.assertIn("escapes repository", errors[0])


if __name__ == "__main__":
    unittest.main()
