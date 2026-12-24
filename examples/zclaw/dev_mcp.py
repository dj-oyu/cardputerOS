"""Isolated CardputerOS development tools for stdio MCP and chat completions."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from sync_strata_test import write


def tool(name, description, **params):
    return dict(name=name, description=description, inputSchema=dict(
        type="object", properties=params, required=list(params), additionalProperties=False))


GIT = tool("git", "CardputerOSのgit（czgitと同じローカル履歴）。/wt/radio内で1コマンド実行。"
           "ブランチ、状態、履歴、差分の確認とテスト済みhello.jsのステージ専用。"
           "終了コードが0以外なら出力の案内を読んで修正。シェル構文やリモート操作は不可。",
           args={"type":"string","description":"git の後の引数のみ。例 status --short"})

# Only these literals can reach the emulator. Never interpolate model text into a shell.
GIT_ARGS = (
    "status", "status --short", "status --porcelain", "status --porcelain=v2",
    "branch", "branch --show-current", "rev-parse --abbrev-ref HEAD", "rev-parse --short HEAD",
    "rev-parse --show-toplevel", "ls-files", "log --oneline", "log --oneline -n 3",
    "diff", "diff --cached", "diff --staged", "diff --cached --name-only",
    "diff --staged --name-only", "diff --cached --stat", "stage hello.js", "add hello.js",
    "help", "help branch", "help status", "help diff", "help add", "fsck",
)

TOOLS = [
    GIT,
    tool("czgit_status", "確認専用。隔離SDのradio作業ツリーの状態を読み取る。作成前とステージ後の確認に使う。A は追加済み、?? は未追跡。"),
    tool("create_hono", "radioにhello.jsを新規作成。Node互換QuickJSとHonoでGET /hello/:name に {name,greeting} を返す。作成後はtest_honoで動作確認。上書き不可。",
         path={"type":"string","enum":["/hello/:name"],"description":"ルート。:name はそのまま渡す。"},
         greeting={"type":"string","minLength":1,"maxLength":48,"description":"日本語の挨拶のみ。例 こんにちは。名前は別フィールドなので含めない。"}),
    tool("read_hono", "生成したhello.jsの全文を確認する。実行や変更はしない。"),
    tool("test_hono", "生成したhello.jsをQEMUで起動し、GET /hello/Sora のHTTPステータス、名前、挨拶を検証して終了。"),
    tool("czgit_add", "ユーザーがステージを依頼し、test_honoに成功した時だけ使う。検証したhello.jsだけを追加。コミットや外部送信はしない。"),
]
TASK = "まずczgitの状態を確認し、Honoで /hello/:name に対し名前と日本語の挨拶をJSONで返すアプリを作って。HTTPでテストして成功したら生成ファイルだけステージし、最後に状態を確認。コミットしない。"
SYSTEM = ("あなたはCardputerOSの開発を手伝うソラ。通常の会話は日本語で簡潔に。"
          "開発依頼はツールで実行し、結果を待って次を決める。独立しない操作は一度に1つ。"
          "失敗したらエラーに従い引数を直す。実行していないことを成功と言わない。"
          "最後にテスト結果とステージ状態を日本語で短く伝える。")


class Worktree:
    def __init__(self, folder, build, scratch):
        self.folder, self.build, self.scratch = folder, build, scratch
        self.created = self.tested = self.staged = self.checked = False
        self.ready = False
        self.git_calls = []

    def boot(self, step):
        try:
            subprocess.run(["wsl","-e","timeout","-k","3","32","python3",
                            "examples/zclaw/openrouter_test.py","device","-B",self.build,
                            "--folder",self.folder.as_posix(),"--step",str(step),
                            "--scratch",self.scratch.as_posix()], check=True, timeout=42,
                           stdout=sys.stderr)
        finally:
            subprocess.run(["wsl","--","pgrep","-af","qemu-system"], stdout=subprocess.DEVNULL)

    def call(self, name, args):
        if name not in {t["name"] for t in TOOLS}:
            raise ValueError("Unknown tool")
        if not isinstance(args,dict) or (name not in ("create_hono","git") and args):
            raise ValueError("不要な引数を取り除いてください")
        if name=="git":
            if set(args)!={"args"} or not isinstance(args["args"],str):
                raise ValueError("args に git の後の引数を指定してください")
            line=" ".join(args["args"].split()).removeprefix("git ")
            if line not in GIT_ARGS:
                raise ValueError("MCPの許可範囲外。状態確認は status --short、ステージは add hello.js")
            if line in ("stage hello.js","add hello.js") and not self.tested:
                raise ValueError("ステージを保留。test_honoの成功が必要です")
        if not self.ready:
            self.boot(0)
            self.ready = True
        if name=="git":
            write(self.folder/"git-request.json",dict(index=GIT_ARGS.index(line),seq=len(self.git_calls)))
            self.boot(5)
            result=json.loads((self.folder/"git-result.json").read_text(encoding="utf8"))
            self.git_calls.append((line,result["exit"]))
            self.staged=result["staged"]
            if self.staged and not result["exit"] and line.startswith(("status","diff --cached","diff --staged")):
                self.checked=True
            if result["exit"]:
                raise ValueError(f"git exited {result['exit']}: {result['output']}")
            return json.dumps(result,ensure_ascii=False)
        if name == "czgit_status":
            self.boot(4)
            self.checked = self.staged
            return (self.folder/"status.json").read_text(encoding="utf-8")
        if name == "create_hono":
            if self.created:
                raise ValueError("作成済み。read_honoで確認してください")
            if set(args) != {"path","greeting"} or args["path"] != "/hello/:name":
                raise ValueError("path は /hello/:name 固定。greeting も指定してください")
            if not isinstance(args["greeting"],str) or not re.fullmatch(
                    r"(?=.*[ぁ-んァ-ヶ一-龯])[ぁ-んァ-ヶ一-龯ー、。！! ]{1,48}", args["greeting"]):
                raise ValueError("greeting は48文字以内の日本語の挨拶。例 こんにちは")
            write(self.folder/"route.json",args)
            self.boot(1)
            self.created = True
            return "created /wt/radio/hello.js"
        if not self.created:
            raise ValueError("先にcreate_honoで作成してください")
        if name == "read_hono":
            return (self.folder/"hello.js").read_text(encoding="utf-8")
        if name == "test_hono":
            self.boot(2)
            self.tested = True
            return (self.folder/"http.json").read_text(encoding="utf-8")
        if name == "czgit_add":
            if not self.tested:
                raise ValueError("ステージを保留。test_honoの成功が必要です")
            if not self.staged:
                self.boot(3)
                self.staged = True
            return "staged hello.js"
        raise ValueError("Unknown tool")


def serve(tree, definitions=TOOLS, instructions=SYSTEM):
    for line in sys.stdin:
        rid = None
        try:
            req = json.loads(line)
            if "id" not in req:
                continue
            rid, method = req["id"], req["method"]
            if method == "initialize":
                version=req.get("params",{}).get("protocolVersion")
                if version not in ("2024-11-05","2025-03-26","2025-06-18","2025-11-25"):
                    version="2025-06-18"
                result = dict(protocolVersion=version, capabilities={"tools":{}},
                              serverInfo=dict(name="sora-dev",version="1.0.0"),
                              instructions=instructions+" この接続専用の一時SDを使用。終了時にSDは破棄されます。")
            elif method == "ping":
                result = {}
            elif method == "tools/list":
                result = dict(tools=definitions)
            elif method == "tools/call":
                params = req["params"]
                try:
                    text = tree.call(params["name"],params.get("arguments",{}))
                    result = dict(content=[dict(type="text",text=text)])
                except (ValueError,subprocess.SubprocessError) as error:
                    result = dict(isError=True,content=[dict(type="text",text=str(error))])
            else:
                raise KeyError(method)
            response = dict(result=result)
        except (KeyError,ValueError,TypeError) as error:
            response = dict(error=dict(code=-32602,message=str(error)))
        print(json.dumps(dict(jsonrpc="2.0",id=rid,**response)),flush=True)


if __name__ == "__main__":
    import os
    parser = argparse.ArgumentParser()
    parser.add_argument("-B",required=True)
    parser.add_argument("--project",type=lambda p:Path(p).resolve())
    args = parser.parse_args()
    os.chdir(Path(__file__).resolve().parents[2])
    folder = Path("build/sora")/datetime.now().strftime("mcp-%Y%m%d-%H%M%S-%f")
    folder.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        scratch=folder/Path(tmp).name
        if args.project:
            import project
            tree=project.Project(folder,args.B,scratch,args.project)
            serve(tree,project.tools(tool,bool(tree.typed),tree.gui),SYSTEM+
                  (project.lsp.INSTRUCTIONS if tree.typed else "")+(project.lsp.GUI_INSTRUCTIONS if tree.gui else "")+
                  (project.lsp.MULTI_INSTRUCTIONS if tree.multi else ""))
        else:
            serve(Worktree(folder,args.B,scratch))
