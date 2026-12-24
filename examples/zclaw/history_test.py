"""Host checks for the Sora event journal."""
import sqlite3
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from history import History


class TestHistory(unittest.TestCase):
    def setUp(self):
        folder=tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.h=History(Path(folder.name),"集中時間を記録")
        self.db=sqlite3.connect(self.h.path)
        self.addCleanup(self.db.close)

    def test_events(self):
        tree=SimpleNamespace(tree="second",files={"logic.ts":"return 2;\n"})
        self.h.model({"model":"local","usage":{"total_tokens":123}})
        self.h.tool("edit_file",{"path":"logic.ts"},"edited logic.ts",tree,"return 1;\n")
        tree.files["logic.ts"]="return 3;\n"
        self.h.tool("run_tests",{},'{"passed":false',tree,None)
        self.h.tool("run_tests",{},'{"passed":true}',tree,None)
        self.h.finish("完了")
        self.assertEqual(list(self.db.execute("SELECT kind FROM events ORDER BY id")),[(0,),(3,),(4,),(5,),(1,)])
        path,patch=self.db.execute("SELECT path,patch FROM events WHERE kind=3").fetchone()
        self.assertEqual(path,"/wt/second/logic.ts")
        self.assertIn("-return 1;\n+return 2;",patch)
        self.assertEqual(self.db.execute("SELECT status,tokens FROM tasks").fetchone(),(1,123))

    def test_credentials(self):
        self.h.add(2,"read_file","OPENROUTER_API_KEY=example")
        self.h.finish("Authorization: Bearer example",True)
        self.assertNotIn("example",str(list(self.db.execute("SELECT body FROM events"))))
        self.assertEqual(self.db.execute("SELECT status FROM tasks").fetchone(),(2,))


if __name__=="__main__":
    unittest.main()
