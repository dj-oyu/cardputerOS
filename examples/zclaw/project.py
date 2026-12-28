"""Edit a private JS/TS project snapshot. Only the isolated guest runs project code."""
from pathlib import Path
import difflib
import json
import os
import re
import subprocess
import sys
import tempfile

from sync_strata_test import write
import lsp
import czgit_vfs

NAME = re.compile(r"[A-Za-z][A-Za-z0-9_-]{0,31}\.(?:m?js|tsx?)")
TASK = ("既存のHonoアプリで単価×個数を返すはずの /total が壊れています。"
        "まずテストで再現し、原因を調べて必要な箇所だけ直して。修正後に再テストし、"
        "差分を確認して成功したら変更だけステージして状態を確認。コミットしないで。")


def tools(tool, typed=False, gui=False):
    path = {"type":"string","description":"一覧にあるファイル名。ディレクトリ指定なし。"}
    return [
        tool("git","czgit VFS上のローカル操作。branch NAME BASE、switch NAME、worktree list、worktree add TREE BRANCH、status --short。変更中はswitch不可。",args={"type":"string","description":"git以降の引数"}),
        tool("open_worktree","既存の作業ツリーを選択する。以降の編集と型検査はこのツリー。切替後は再読込。",tree={"type":"string"}),
        tool("list_files", "作業中のJS/TS/TSXファイル一覧を取得。check.mjs、check.jsonは読取専用のテスト。"),
        tool("read_file", "現在のソースを行番号なしで読む。編集前に対象を確認する。", path=path),
        tool("edit_file", "1か所だけ完全一致する文字列を置き換える。テスト結果は無効になる。変更後はrun_testsを実行。",
             path=path, old={"type":"string","description":"元のコードの一部。空白も一致させる。"},
             new={"type":"string","description":"置換後のコード。差分記号なし。"}),
        tool("run_tests", "TSは型検査と端末のtscを通し、隔離したQEMUのQuickJSで実行。例外、実測値、期待値を確認する。"),
        tool("show_diff", "元のソースと現在の作業コピーの差分を確認する。"),
        tool("czgit_add", "依頼がある場合のみ、テストに合格した変更ファイルだけを隔離SDでステージする。"),
        tool("czgit_status", "作業コピーの変更一覧と隔離SDでステージしたファイルを確認。ホスト側のGitは操作しない。"),
    ] + (lsp.tools(tool) if typed else []) + ([tool("ui_types","ZCodeのui.d.tsからJSX部品と描画型を取得する。",
        symbols={"type":"array","items":{"type":"string"},"description":"例 Canvas, UI.Context, Button, UI.ButtonProps"})] if gui else [])


def snapshot(root):
    files = {}
    for p in sorted(root.iterdir()):
        if p.suffix not in (".js",".mjs",".ts",".tsx",".json"):
            continue
        if p.suffix==".json" and p.name not in ("expected.json","check.json"):
            continue
        if (not NAME.fullmatch(p.name) and p.name not in ("expected.json","check.json")) or p.is_symlink() or not p.is_file() or p.is_reserved():
            raise ValueError("Unsupported file: "+p.name)
        if p.stat().st_size>16384 or p.name.lower() in {k.lower() for k in files}:
            raise ValueError("Oversized or duplicate file")
        files[p.name]=p.read_bytes().decode("utf8")
    gui=any(p.endswith(".tsx") for p in files)
    check = files.pop("check.json" if gui else "check.mjs")
    expected = json.loads(files.pop("expected.json"))
    if "check.json" in files or "check.mjs" in files:
        raise ValueError("Use check.json only for TSX and check.mjs otherwise")
    if gui:
        keys=gui_keys(check)
        if not isinstance(expected,list) or len(expected)!=len(keys)+1 or any(type(x)!=int for x in expected):
            raise ValueError("Expected frame IDs for initial screen and each key")
    if not 1<=len(files)<=12:
        raise ValueError("Expected 1-12 JS/TS modules")
    entry_point(files)
    return files,check,expected


def entry_point(files):
    names=[p for p in files if p.endswith((".ts",".tsx"))]
    if len(names)<2:
        return (names[0] if names else None),False
    if len({Path(p).stem.lower() for p in names})!=len(names):
        raise ValueError("TS/TSX files would emit the same JS filename")
    views=[p for p in names if p.endswith(".tsx")]
    if len(views)==1:
        return views[0],True
    entry="App.tsx" if views else "main.ts"
    if entry not in names:
        raise ValueError("Multiple modules require "+entry)
    return entry,True


def gui_keys(check):
    keys=json.loads(check)
    if not isinstance(keys,list) or not 1<=len(keys)<=10 or any(
            k not in ("ENTER","LEFT","RIGHT","UP","DOWN") for k in keys):
        raise ValueError("Expected 1-10 GUI keys")
    return keys


class Project:
    def __init__(self, folder, build, scratch, root):
        self.folder,self.build,self.scratch=folder,build,scratch
        self.base,self.check,self.expected=snapshot(root)
        self.typed,self.multi=entry_point(self.base)
        self.gui=bool(self.typed and self.typed.endswith(".tsx"))
        self.test_name="check.json" if self.gui else "check.mjs"
        self.tree="radio"
        self.ready=False
        self.files=None
        self.ops=0
        self.tested=None
        self.staged=[]
        self.index={}
        self.checked=False
        self.seq=0
        self.read=set()

    def invalidate(self):
        self.files=None
        self.tested=None
        self.read.clear()
        self.checked=False
        self.staged=self.index.get(self.tree,[])

    def ensure(self):
        if not self.ready:
            imported=self.vfs("seed",files=self.base)["files"]
            if imported!=self.base:
                raise ValueError("czgit import mismatch")
            self.ready=True
            self.files=imported

    def refresh(self):
        self.ensure()
        if self.files is None:
            files=self.vfs("view")["files"]
            if files.keys()!=self.base.keys():
                raise ValueError("Unexpected project layout")
            self.files=files

    def vfs(self, op, **params):
        self.ops+=1
        return self.exchange(f"vfs-{self.ops}",dict(op=op,tree=self.tree,**params))

    def git(self,line):
        line=czgit_vfs.command(line)
        self.ensure()
        try:
            result=self.vfs("git",line=line)
        except Exception:
            self.invalidate()
            raise
        if result["exit"]:
            raise ValueError(result["output"] or "czgit failed")
        if line.startswith("switch "):
            self.index.pop(self.tree,None)
            self.invalidate()
        return result

    def diff(self):
        return "".join("".join(difflib.unified_diff(self.base[p].splitlines(True),
                       text.splitlines(True),"a/"+p,"b/"+p)) for p,text in self.files.items())

    def guest(self, stage):
        if stage:
            return self.vfs("stage",stage=stage)
        self.seq+=1
        return self.exchange(f"run-{self.seq}",dict(op="test",tree=self.tree,
                             names=list(self.files),check=self.check))

    def exchange(self,name,request):
        job=self.folder/name
        job.mkdir()
        write(self.scratch/"input.json",request)
        try:
            subprocess.run(["wsl","-e","timeout","-k","3","65" if self.multi else "40","python3","examples/zclaw/project.py",
                            self.build,job.as_posix(),self.scratch.as_posix()],
                           check=True,timeout=75 if self.multi else 48,stdout=sys.stderr)
        except subprocess.SubprocessError as exc:
            raise ValueError(f"QEMU操作に失敗しました。テスト成功は未確認です。{job.name}/qemu.log を確認してください") from exc
        finally:
            subprocess.run(["wsl","--","pgrep","-af","qemu-system"],stdout=subprocess.DEVNULL)
        result=json.loads((self.scratch/"reply.json").read_text(encoding="utf8"))
        if "error" in result and request["op"]!="test":
            raise ValueError(result["error"])
        return result

    def call(self,name,args):
        if name=="ui_types" and self.gui and isinstance(args,dict) and set(args)=={"symbols"}:
            return json.dumps(lsp.ui_types(args["symbols"]),ensure_ascii=False)
        if name=="git" and isinstance(args,dict) and set(args)=={"args"} and isinstance(args["args"],str):
            return json.dumps(self.git(args["args"]),ensure_ascii=False)
        if name=="open_worktree" and isinstance(args,dict) and set(args)=={"tree"}:
            tree=args["tree"]
            if not isinstance(tree,str) or not re.fullmatch(czgit_vfs.ID,tree):
                raise ValueError("Invalid tree")
            listing=self.git("worktree list")["output"]
            if not any(row.startswith("/wt/"+tree+" ") for row in listing.splitlines()):
                raise ValueError("git worktree list で確認してください")
            self.tree=tree
            self.invalidate()
            return "/wt/"+tree
        required={"read_file":{"path"},"edit_file":{"path","old","new"}}.get(name,set())
        if name in lsp.METHODS:
            required={"path"}
            if name!="lsp_diagnostics":
                required.add("after" if name=="lsp_completion" else "symbol")
        if not isinstance(args,dict) or set(args)!=required or not all(isinstance(v,str) for v in args.values()):
            raise ValueError("引数を定義に合わせてください")
        if name not in {*lsp.METHODS,"list_files","read_file","edit_file","show_diff","run_tests","czgit_add","czgit_status"}:
            raise ValueError("Unknown tool")
        if name=="list_files":
            # The isolated session allows edits only. All branches share the
            # imported path set, so listing after switch needs no blob reads.
            self.ensure()
            return json.dumps([*self.base,self.test_name])
        self.refresh()
        path=args.get("path")
        if name in lsp.METHODS:
            value=lsp.query(self.files,name,args,tree=self.tree)
            return json.dumps(value,ensure_ascii=False)
        changed=[p for p in self.files if self.files[p]!=self.base[p]]
        if name=="read_file":
            if path==self.test_name:
                return self.check
            if path not in self.files:
                raise ValueError("list_filesでファイル名を確認してください")
            self.read.add(path)
            return self.files[path]
        if name=="edit_file":
            if self.staged:
                raise ValueError("ステージ済みのセッションは編集できません")
            if path not in self.files or path not in self.read:
                raise ValueError("編集可能なファイルをread_fileで先に確認してください")
            old,new=args["old"],args["new"]
            text=self.files[path]
            if "\r\n" in text:
                old,new=(s.replace("\r\n","\n").replace("\n","\r\n") for s in (old,new))
            if not old or old==new or text.find(old)<0 or text.find(old)!=text.rfind(old):
                raise ValueError("oldが一意に一致しないか変更がありません。読み直してください")
            text=text.replace(old,new,1)
            if len(text.encode())>16384 or "\0" in text:
                raise ValueError("Invalid source")
            self.tested=None
            try:
                updated=self.vfs("edit",name=path,before=self.files[path],after=text)
                if updated["text"]!=text:
                    raise ValueError("VFS write mismatch")
            except Exception:
                self.invalidate()
                raise
            self.files[path]=updated["text"]
            (self.folder/"changes.diff").write_bytes(self.diff().encode())
            return "edited "+path
        if name=="show_diff":
            return self.diff() or "No changes"
        if name=="run_tests":
            self.tested=None
            if self.typed:
                diagnostics=lsp.query(self.files,"lsp_diagnostics",{"path":self.typed},tree=self.tree)
                if diagnostics:
                    return json.dumps(dict(passed=False,diagnostics=diagnostics[:8]),ensure_ascii=False)
            result=self.guest([])
            passed="actual" in result and json.dumps(result["actual"],sort_keys=True)==json.dumps(self.expected,sort_keys=True)
            if passed:
                self.tested=self.files.copy()
            return json.dumps(dict(passed=passed,expected=self.expected,**result),ensure_ascii=False)[:2048]
        if name=="czgit_add":
            if self.tested!=self.files or not changed:
                raise ValueError("現在の変更をrun_testsで検証してください")
            if not self.staged:
                result=self.guest(changed)
                self.staged=result["staged"]
                self.index[self.tree]=self.staged
            return json.dumps(dict(staged=self.staged))
        if name=="czgit_status":
            status=self.git("status --short")["output"].splitlines()
            self.checked=bool(changed and sorted(self.staged)==sorted(changed)
                              and sorted(status)==sorted("M  "+p for p in changed))
            return json.dumps(dict(changed=changed,staged=self.staged,
                                   tree=self.tree,guest_status=status))
        raise ValueError("Unknown tool")


def device(build, job, scratch):
    job,scratch=job.resolve(),scratch.resolve()
    data=json.loads((scratch/"input.json").read_text(encoding="utf8"))
    tree=data["tree"]
    if not re.fullmatch(czgit_vfs.ID,tree):
        raise ValueError("Invalid tree")
    names=data.get("names",data.get("files",data.get("stage",[])))
    if not all(NAME.fullmatch(p) and p!="check.mjs" for p in names):
        raise ValueError("Invalid source names")
    entry,multi=entry_point(names)
    gui=bool(entry and entry.endswith(".tsx"))
    source=Path(__file__).resolve().parent
    os.chdir(build.parents[1])
    if data["op"]!="test":
        reply=czgit_vfs.transaction(build,scratch,job,data,source)
        write(scratch/"reply.json",reply)
        if data["op"] in ("git","stage"):
            write(job/"result.json",reply)
        return
    with tempfile.TemporaryDirectory(dir=build) as temp:
        t=Path(temp)
        card=t/"project.img"
        # Untrusted programs only see a disposable copy of the virtual disk.
        subprocess.run(["cp","--sparse=always",scratch/"project.img",card],check=True)
        fat=f"{card}@@1048576"
        if not gui:
            (t/"check.mjs").write_bytes(data["check"].replace("/wt/radio/",f"/wt/{tree}/").encode())
            subprocess.run(["mcopy","-i",fat,t/"check.mjs","::check.mjs"],check=True)
        steps=["wait boot complete","sleep 1"]
        js="/sd/compiled.js"
        if multi:
            js="/sd/out/"+Path(entry).stem+".js"
            steps += [rf"serial tsc --project /wt/{tree}/{entry} /sd/modules.json\n",
                      "wait Modules saved","sleep 0.4",r"serial node /sd/emit.mjs\n",
                      "wait modules-ready","sleep 0.4"]
        elif entry:
            steps += [f"serial tsc /wt/{tree}/{entry} /sd/compiled.js\\n","wait JavaScript saved","sleep 0.4"]
        if gui:
            keys=gui_keys(data["check"])
            steps += [rf"serial jsapp {js}\n","sleep 2",r"serial ps -p\n",
                      r"waitnew run\s+1\s+.*jsapp",f"shot {t}/0.png"]
            for i,key in enumerate(keys,1):
                steps += ["key "+key,"sleep 0.5",f"shot {t}/{i}.png"]
            steps += ["key ESC","sleep 0.6",r"serial ps -p\n"]
        else:
            steps += [r"serial node /sd/run.mjs\n","wait suite-finished"]
        steps.append("sleep 0.5")
        proc=subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img","--sd",card,
                             "--timeout","55" if multi else "32","--run","; ".join(steps)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        (job/"qemu.log").write_bytes(proc.stdout)
        if gui:
            frames=[]
            for i in range(len(keys)+1):
                shot=t/f"{i}.png"
                if not shot.exists():
                    break
                pixels=shot.read_bytes()
                (job/shot.name).write_bytes(pixels)
                frames.append(pixels)
        proc.check_returncode()
        fat=f"{card}@@1048576"
        if multi:
            (job/"modules.json").write_bytes(subprocess.check_output(["mtype","-i",fat,"::modules.json"]))
        if gui:
            if len(frames)!=len(keys)+1 or b"jsapp" in proc.stdout.rsplit(b"PPID",1)[-1]:
                raise RuntimeError("Missing GUI frames or jsapp did not exit")
            result=dict(keys=keys,actual=[frames.index(frame) for frame in frames])
        else:
            result=json.loads(subprocess.check_output(["mtype","-i",fat,"::result.json"]))
        write(job/"result.json",result)
        write(scratch/"reply.json",result)


if __name__=="__main__":
    device(*map(Path,sys.argv[1:]))
