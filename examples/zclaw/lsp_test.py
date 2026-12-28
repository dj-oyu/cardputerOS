"""Host tests against the packaged TypeScript compiler used by ZCode."""
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock

import lsp
from project_test import memory_project


class LanguageTests(unittest.TestCase):
    def test_project_imports_and_recheck(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree=memory_project(Path(tmp),Path(__file__).with_name("focus"))
            tree.guest=Mock(side_effect=AssertionError("Invalid dependency must not boot"))
            app=dict(path="App.tsx")
            args=dict(**app,symbol="advance")
            self.assertIn("advance(s: Session): Session",tree.call("lsp_hover",args))
            for symbol,origin in [("advance","logic.ts"),("Meter","Meter.tsx")]:
                loc,=json.loads(tree.call("lsp_definition",dict(**app,symbol=symbol)))
                self.assertEqual(loc["uri"],lsp.URI+origin)
            refs=json.loads(tree.call("lsp_references",dict(**app,symbol="Session")))
            self.assertEqual({r["uri"] for r in refs},{lsp.URI+p for p in tree.files})
            members=json.loads(tree.call("lsp_completion",dict(path="Meter.tsx",after="session.")))
            self.assertEqual(set(members),{"minutes","target"})
            self.assertEqual(tree.call("lsp_diagnostics",app),"[]")
            tree.call("read_file",{"path":"logic.ts"})
            tree.call("edit_file",dict(path="logic.ts",old="minutes: number",new="minutes: string"))
            self.assertIn("App.tsx: TS2322",tree.call("lsp_diagnostics",{"path":"logic.ts"}))
            self.assertIn("App.tsx: TS2322",tree.call("run_tests",{}))
            tree.call("edit_file",dict(path="logic.ts",old="minutes: string",new="minutes: number"))
            self.assertEqual(tree.call("lsp_diagnostics",app),"[]")
            tree.guest.assert_not_called()

    def test_tsx_sdk_and_diagnostics(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree=memory_project(Path(tmp),Path(__file__).with_name("water"))
            tree.guest=Mock(side_effect=AssertionError("Invalid TSX must not boot"))
            args={"path":"Water.tsx"}
            tree.call("read_file",args)
            sdk=json.loads(tree.call("ui_types",{"symbols":["UI.Context","Canvas","UI.Paint"]}))
            self.assertIn("fillRect",sdk["UI.Context"])
            self.assertIn("onFrame",sdk["Canvas"])
            self.assertIn("readonly [Color,Color]",sdk["UI.Paint"])
            tree.call("edit_file",dict(**args,old="<Text>{cups}</Text>",
                       new="<Canvas draw={ctx=>{ctx.fillRect(0,0,10,cups)}}/>"))
            self.assertIn("UI.Context",tree.call("lsp_hover",dict(**args,symbol="ctx")))
            self.assertEqual(tree.call("lsp_diagnostics",args),"[]")
            tree.call("edit_file",dict(**args,old="ctx.fillRect",new="ctx.fillCircle"))
            self.assertIn("TS2339",tree.call("run_tests",{}))
            tree.guest.assert_not_called()

    def test_utf16_and_members(self):
        source='const label="電池😀"; const sample={pct:1,power:"usb"};\r\nsample.pct;\nsample.p'
        files={"main.ts":source}
        args=dict(path="main.ts",symbol="sample")
        self.assertIn("pct: number",lsp.query(files,"lsp_hover",args))
        loc,=lsp.query(files,"lsp_definition",args)
        self.assertEqual(loc["range"]["start"],dict(line=0,character=source.index("sample")+1))
        self.assertEqual(len(lsp.query(files,"lsp_references",args)),3)
        self.assertEqual(set(lsp.query(files,"lsp_completion",dict(path="main.ts",after="sample."))),
                         {"pct","power"})

    def test_invalidated_diagnostics(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree=memory_project(Path(tmp),Path(__file__).with_name("battery"))
            tree.guest=Mock(side_effect=AssertionError("Must not run invalid source"))
            path={"path":"battery.ts"}
            tree.call("read_file",path)
            self.assertIn("TS2322",tree.call("run_tests",{}))
            tree.call("edit_file",dict(**path,old="return null;",new='return {label:"--",tone:"muted"};'))
            self.assertEqual(json.loads(tree.call("lsp_diagnostics",path)),[])
            tree.call("edit_file",dict(**path,old='tone:"muted"',new='tone:"oops"'))
            self.assertIn("TS2322",tree.call("lsp_diagnostics",path))
            tree.guest.assert_not_called()

    def test_cross_file_definition(self):
        files={"main.ts":'import {foo} from "./other";\nfoo(1);',"other.ts":"export function foo(x:number){return x}"}
        loc,=lsp.query(files,"lsp_definition",dict(path="main.ts",symbol="foo"))
        self.assertEqual(loc["uri"],lsp.URI+"other.ts")


if __name__=="__main__":
    unittest.main()
