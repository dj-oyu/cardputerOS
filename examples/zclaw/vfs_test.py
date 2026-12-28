"""Exercise isolated czgit VFS sessions on a time-limited QEMU guest."""
import argparse
import json
from pathlib import Path
import tempfile

from project import Project

def test(build,folder):
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        p=Project(folder,build,Path(tmp),Path("examples/node/Focus"))
        def call(name,**args):
            print(name,args,flush=True)
            result=p.call(name,args)
            print(result[:190],flush=True)
            return result
        def git(line):
            result=json.loads(call("git",args=line))
            if line.startswith(("worktree add","switch ")):
                assert "payload_read=0 payload_write=0 blob_queries=0" in result["stats"]
            return result
        assert "App.tsx" in call("list_files")
        git("branch feature main")
        git("switch feature")
        git("switch main")
        git("worktree add second feature")
        call("open_worktree",tree="second")
        assert "/wt/second/logic.ts" in call("lsp_definition",path="App.tsx",symbol="advance")
        call("read_file",path="logic.ts")
        call("edit_file",path="logic.ts",old="minutes: number",new="minutes: string")
        assert "TS2322" in call("lsp_diagnostics",path="App.tsx")
        call("open_worktree",tree="radio")
        assert call("lsp_diagnostics",path="App.tsx")=="[]"
        assert "minutes: number" in call("read_file",path="logic.ts")
        call("open_worktree",tree="second")
        assert "minutes: string" in call("read_file",path="logic.ts")
        call("edit_file",path="logic.ts",old="minutes: string",new="minutes: number /* minutes */")
        assert json.loads(call("run_tests"))["passed"]
        call("czgit_add")
        assert json.loads(call("czgit_status"))["staged"]==["logic.ts"]

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("-B",required=True)
    args=parser.parse_args()
    folder=Path(tempfile.mkdtemp(dir="build/sora",prefix="vfs-")).resolve().relative_to(Path.cwd())
    print(folder,flush=True)
    test(args.B,folder)
