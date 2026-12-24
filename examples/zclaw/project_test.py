"""Host-only checks for the MCP edit and stage boundaries."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock

from project import Project, gui_keys, entry_point
from dev_mcp import Worktree


def memory_project(folder,root):
    """Mock only the guest boundary for tests that never boot QEMU."""
    tree=Project(folder,None,None,root)
    def exchange(op,**params):
        if op=="seed":
            return {"files":dict(params["files"])}
        if op=="edit":
            return {"text":params["after"]}
        if op=="git":
            return {"exit":0,"output":"M  price.js" if tree.staged else ""}
        raise AssertionError(op)
    tree.vfs=Mock(side_effect=exchange)
    return tree


class GitAliasTest(unittest.TestCase):
    def test_git_scope_before_boot(self):
        tree = Worktree(None, None, None)
        tree.boot = Mock()
        for args in [{}, {"args": ["status"]}, {"args": "push origin main"},
                     {"args": "status; echo bad"}, {"args": "add other.js"},
                     {"args": "git add hello.js"}, {"args": "stage hello.js"}]:
            with self.assertRaises(ValueError):
                tree.call("git", args)
        tree.boot.assert_not_called()


class EditTest(unittest.TestCase):
    def test_entry_point(self):
        self.assertEqual(entry_point(["logic.ts","View.tsx"]),("View.tsx",True))
        self.assertEqual(entry_point(["Meter.tsx","App.tsx","logic.ts"]),("App.tsx",True))
        self.assertEqual(entry_point(["a.ts","main.ts"]),("main.ts",True))
        for paths in (["a.ts","b.ts"],["A.tsx","B.tsx"],["App.tsx","app.ts"]):
            with self.assertRaises(ValueError):
                entry_point(paths)

    def test_gui_keys(self):
        self.assertEqual(gui_keys('["ENTER","LEFT"]'),["ENTER","LEFT"])
        for data in ('[]','["ENTER; serial ls"]','"RIGHT"','[1]','["ESC"]'):
            with self.assertRaises(ValueError):
                gui_keys(data)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tree = memory_project(Path(tmp.name),Path(__file__).with_name("repair"))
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
            {"staged":["price.js"],"status":["M  price.js"]}])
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
