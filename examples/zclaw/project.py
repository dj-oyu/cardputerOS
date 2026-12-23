"""Edit a private JS project snapshot. Only the isolated guest executes JS."""
from pathlib import Path
import difflib
import json
import os
import re
import sqlite3
import subprocess
import sys
import tempfile

from sync_strata_test import write

NAME = re.compile(r"[A-Za-z][A-Za-z0-9_-]{0,31}\.m?js")
TASK = ("既存のHonoアプリで単価×個数を返すはずの /total が壊れています。"
        "まずテストで再現し、原因を調べて必要な箇所だけ直して。修正後に再テストし、"
        "差分を確認して成功したら変更だけステージして状態を確認。コミットしないで。")


def tools(tool):
    path = {"type":"string","description":"一覧にあるファイル名。ディレクトリ指定なし。"}
    return [
        tool("list_files", "作業中のJSファイル一覧を取得。check.mjsは読取専用のテスト。"),
        tool("read_file", "現在のソースを行番号なしで読む。編集前に対象を確認する。", path=path),
        tool("edit_file", "1か所だけ完全一致する文字列を置き換える。テスト結果は無効になる。変更後はrun_testsを実行。",
             path=path, old={"type":"string","description":"元のコードの一部。空白も一致させる。"},
             new={"type":"string","description":"置換後のコード。差分記号なし。"}),
        tool("run_tests", "現在のJSを隔離したQEMUのQuickJSで実行。例外、実測値、期待値を確認する。"),
        tool("show_diff", "元のソースと現在の作業コピーの差分を確認する。"),
        tool("czgit_add", "依頼がある場合のみ、テストに合格した変更ファイルだけを隔離SDでステージする。"),
        tool("czgit_status", "作業コピーの変更一覧と隔離SDでステージしたファイルを確認。ホスト側のGitは操作しない。"),
    ]


def snapshot(root):
    files = {}
    for p in sorted(root.iterdir()):
        if p.suffix not in (".js",".mjs",".json"):
            continue
        if p.suffix==".json" and p.name!="expected.json":
            continue
        if (not NAME.fullmatch(p.name) and p.name!="expected.json") or p.is_symlink() or not p.is_file() or p.is_reserved():
            raise ValueError("Unsupported file: "+p.name)
        if p.stat().st_size>16384 or p.name.lower() in {k.lower() for k in files}:
            raise ValueError("Oversized or duplicate file")
        files[p.name]=p.read_bytes().decode("utf8")
    check = files.pop("check.mjs")
    expected = json.loads(files.pop("expected.json"))
    if not 1<=len(files)<=12:
        raise ValueError("Expected 1-12 JS modules")
    return files,check,expected


class Project:
    def __init__(self, folder, build, scratch, root):
        self.folder,self.build,self.scratch=folder,build,scratch
        self.base,self.check,self.expected=snapshot(root)
        self.files=self.base.copy()
        self.tested=None
        self.staged=[]
        self.checked=False
        self.seq=0
        self.read=set()
        self.save()

    def save(self):
        write(self.folder/"sources.json",self.files)
        output=self.folder/"work"
        output.mkdir(exist_ok=True)
        for path,text in self.files.items():
            (output/path).write_bytes(text.encode())
        (self.folder/"check.mjs").write_bytes(self.check.encode())
        (self.folder/"changes.diff").write_bytes(self.diff().encode())

    def diff(self):
        return "".join("".join(difflib.unified_diff(self.base[p].splitlines(True),
                       text.splitlines(True),"a/"+p,"b/"+p)) for p,text in self.files.items())

    def guest(self, stage):
        self.seq+=1
        job=self.folder/f"run-{self.seq}"
        job.mkdir()
        write(job/"input.json",dict(files=self.files,check=self.check,stage=stage))
        try:
            subprocess.run(["wsl","-e","timeout","-k","3","40","python3","examples/zclaw/project.py",
                            self.build,job.as_posix(),self.scratch.as_posix()],
                           check=True,timeout=48,stdout=sys.stderr)
        except subprocess.SubprocessError as exc:
            raise ValueError(f"QEMU操作に失敗しました。テスト成功は未確認です。{job.name}/qemu.log を確認してください") from exc
        finally:
            subprocess.run(["wsl","--","pgrep","-af","qemu-system"],stdout=subprocess.DEVNULL)
        return json.loads((job/"result.json").read_text(encoding="utf8"))

    def call(self,name,args):
        required={"read_file":{"path"},"edit_file":{"path","old","new"}}.get(name,set())
        if not isinstance(args,dict) or set(args)!=required or not all(isinstance(v,str) for v in args.values()):
            raise ValueError("引数を定義に合わせてください")
        path=args.get("path")
        changed=[p for p in self.files if self.files[p]!=self.base[p]]
        if name=="list_files":
            return json.dumps([*self.files,"check.mjs"])
        if name=="read_file":
            if path=="check.mjs":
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
            if not old or old==new or text.find(old)<0 or text.find(old)!=text.rfind(old):
                raise ValueError("oldが一意に一致しないか変更がありません。読み直してください")
            text=text.replace(old,new,1)
            if len(text.encode())>16384 or "\0" in text:
                raise ValueError("Invalid source")
            self.files[path]=text
            self.tested=None
            self.save()
            return "edited "+path
        if name=="show_diff":
            return self.diff() or "No changes"
        if name=="run_tests":
            self.tested=None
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
                self.status=result["status"]
            return json.dumps(dict(staged=self.staged))
        if name=="czgit_status":
            self.checked=bool(changed and self.staged==changed)
            return json.dumps(dict(changed=changed,staged=self.staged,
                                   guest_status=self.status if self.staged else None))
        raise ValueError("Unknown tool")


def device(build, job, scratch):
    job,scratch=job.resolve(),scratch.resolve()
    data=json.loads((job/"input.json").read_text(encoding="utf8"))
    files,stage=data["files"],data["stage"]
    if not all(NAME.fullmatch(p) and p!="check.mjs" for p in files) or not set(stage)<=files.keys():
        raise ValueError("Invalid source names")
    source=Path(__file__).resolve().parent
    os.chdir(build.parents[1])
    sys.path.insert(0,"tests/integration")
    from czgit_fixture import database
    with tempfile.TemporaryDirectory(dir=build) as temp:
        t=Path(temp)
        card=t/"project.img"
        write(t/"sources.json",files)
        (t/"check.mjs").write_bytes(data["check"].encode())
        subprocess.run([sys.executable,"examples/zclaw/image.py","-B",build,"--emu","--no-music",
                        "--no-firmware","-o",card,"--extra",f"{t}/sources.json=sources.json",
                        "--extra",f"{t}/check.mjs=check.mjs","--extra",f"{source}/project_load.mjs=load.mjs",
                        "--extra",f"{source}/project_run.mjs=run.mjs"],check=True)
        steps=["wait boot complete","sleep 1",r"serial czgit init\n","sleep 1",
               r"serial czgit checkout main radio\n","sleep 0.8",r"serial node /sd/load.mjs\n",
               "wait sources-ready","sleep 0.3"]
        if stage:
            steps += [r"serial cd /wt/radio\n","sleep 0.4"]
            for p in stage:
                steps += [f"serial czgit add {p}\\n","sleep 0.5"]
            steps += [r"serial czgit status --short\n","sleep 0.6",r"serial czgit fsck\n","wait fsck: OK"]
        else:
            steps += [r"serial node /sd/run.mjs\n","wait suite-finished"]
        steps.append("sleep 0.5")
        proc=subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img","--sd",card,
                             "--timeout","24","--run","; ".join(steps)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        (job/"qemu.log").write_bytes(proc.stdout)
        proc.check_returncode()
        fat=f"{card}@@1048576"
        db=sqlite3.connect(":memory:")
        db.deserialize(database(fat))
        working=dict(db.execute("SELECT path,data FROM working JOIN blobs USING(hash) WHERE tree='radio'"))
        staged=dict(db.execute("SELECT path,data FROM staged JOIN blobs USING(hash)"))
        if working!={p:s.encode() for p,s in files.items()} or staged!={p:working[p] for p in stage}:
            raise RuntimeError("Guest worktree or index mismatch")
        if stage:
            import shutil
            shutil.copyfile(card,scratch/"staged.img")
            status=re.findall(r"^(?:A  |\?\? )[A-Za-z][A-Za-z0-9_-]*\.m?js$",
                              proc.stdout.decode(errors="replace").replace("\r",""),re.M)
            if sorted(status)!=sorted(("A  " if p in staged else "?? ")+p for p in files):
                raise RuntimeError("czgit status disagrees with staged contents")
            write(job/"result.json",dict(staged=sorted(staged),status=status))
        else:
            result=json.loads(subprocess.check_output(["mtype","-i",fat,"::result.json"]))
            write(job/"result.json",result)


if __name__=="__main__":
    device(*map(Path,sys.argv[1:]))
