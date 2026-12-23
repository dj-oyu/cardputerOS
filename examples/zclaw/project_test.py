"""Host-only checks for the MCP edit and stage boundaries."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock

from project import Project


class EditTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tree = Project(Path(tmp.name), None, None, Path(__file__).with_name("repair"))
        self.call = self.tree.call
        self.change = dict(path="price.js", old="price + quantity", new="price * count")

    def test_scope(self):
        for bad in ["../price.js", "/sd/check.mjs", "expected.json"]:
            with self.assertRaises(ValueError):
                self.call("read_file", {"path":bad})
        with self.assertRaises(ValueError):
            self.call("edit_file", self.change)
        self.call("read_file", {"path":"check.mjs"})
        with self.assertRaises(ValueError):
            self.call("edit_file", dict(path="check.mjs", old="app", new="other"))
        self.call("read_file", {"path":"price.js"})
        for old in ["", "price", "absent"]:
            with self.assertRaises(ValueError):
                self.call("edit_file", dict(self.change, old=old))

    def test_stage_only_tested_version(self):
        self.tree.guest = Mock(side_effect=[{"error":"ReferenceError"},
            {"actual":[360,0,17,378]}, {"actual":[360,0,17,378]},
            {"staged":["price.js"],"status":["?? app.js","A  price.js"]}])
        self.call("read_file", {"path":"price.js"})
        self.call("run_tests", {})
        self.call("edit_file", self.change)
        self.assertIn("+    return price * count;", self.call("show_diff", {}))
        with self.assertRaises(ValueError):
            self.call("czgit_add", {})
        self.call("run_tests", {})
        self.call("edit_file", dict(path="price.js", old="price * count", new="count * price"))
        with self.assertRaises(ValueError):
            self.call("czgit_add", {})
        self.call("run_tests", {})
        self.call("czgit_add", {})
        self.tree.guest.assert_called_with(["price.js"])
        self.call("czgit_status", {})
        self.assertTrue(self.tree.checked)


if __name__=="__main__":
    unittest.main()
