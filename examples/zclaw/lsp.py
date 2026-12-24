"""Bounded LSP client for the current in-memory project revision."""
import json
import re
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
SDK = HERE.parents[1]/"build/sora/tools/typescript"
URI = "file:///wt/radio/"
INSTRUCTIONS = ("TypeScriptではread_file後にlsp_hoverで型を確認してから実装する。"
                "編集後はlsp_diagnosticsを使い、エラーを解消してからrun_testsで検証する。"
                "any、型アサーション、診断抑制で回避しない。")
METHODS = {"lsp_hover":"hover", "lsp_definition":"definition", "lsp_references":"references",
           "lsp_completion":"completion", "lsp_diagnostics":"diagnostic"}


GUI_INSTRUCTIONS = ("TSXはグローバルのUI部品とredrawを使い、export default function App()で返す。"
                    "画面は320×170、外周8pxを除き304×154以内。Buttonは高さ26。Canvasは幅296以下、ボタン併用時は高さ110以下。"
                    "Canvasの座標は左上原点で範囲外は切れる。色は0xRRGGBB、文字はfontSizeとfillTextを使う。"
                    "read_file、lsp_hover、ui_types(必要な型をまとめて1回)の次はすぐedit_fileで実装。"
                    "未使用の名前はhover不可。SDKのソースや他のファイルは探索せず診断を見て修正する。"
                    "編集前にui_typesでCanvas、UI.Context、Button、UI.ButtonProps等の実際のSDK宣言を確認する。"
                    "Canvasのdrawはshapogfxの静的ベクター描画、onFrameは別のCanvasContext。"
                    "run_testsはjsappでcheck.jsonのキー列を押し、初期画面と各操作後の画像を比較。値は最初に同じ画面が現れた0始まりの番号。"
                    "報告は実行したキー列で確認した範囲に限定する。画像の内容や未操作の上限値は合格結果から推測しない。")


MULTI_INSTRUCTIONS = ("複数ファイル構成。関連ファイルを一度ずつ読み、型を確認したら対象ファイルだけを編集。"
                      "相対importは出力先の拡張子.jsを使う。例 ./logic.js はlogic.tsを解決。"
                      "importした名前を利用側でlsp_hoverして型を確認、lsp_definitionで定義元へ移動可能。"
                      "lsp_diagnosticsは1回で全TS/TSXを検査。run_testsは端末のtsc --projectでまとめて変換する。")


def ui_types(symbols):
    if not isinstance(symbols,list) or not 1<=len(symbols)<=10 or not all(isinstance(s,str) for s in symbols):
        raise ValueError("型名または部品名を1〜10個指定してください")
    return request({},"zcode/uiTypes",{"symbols":symbols})


def tools(tool):
    path = {"type":"string","description":"TypeScriptファイル名"}
    symbol = {"type":"string","description":"型を知りたい識別子。最初の完全一致を使用。例 sample"}
    return [
        tool("lsp_hover","編集前に必ず使う。ZCodeで推論された型、関数の引数と戻り値を取得。",path=path,symbol=symbol),
        tool("lsp_definition","識別子の定義位置を返す。位置は0始まりのUTF-16。",path=path,symbol=symbol),
        tool("lsp_references","型や関数を変更する前に参照箇所を調べる。",path=path,symbol=symbol),
        tool("lsp_completion","指定したテキストの直後で補完候補を取得。",path=path,
             after={"type":"string","description":"ソース中の文字列。例 sample."}),
        tool("lsp_diagnostics","全TS/TSXの最新ソースをstrictで型検査する。エラーを直してからrun_testsを実行。",path=path),
    ]


def frame(method, params, rid=None):
    msg=dict(jsonrpc="2.0",method=method,params=params)
    if rid is not None:
        msg["id"]=rid
    body=json.dumps(msg,ensure_ascii=False).encode()
    return f"Content-Length: {len(body)}\r\n\r\n".encode()+body


def query(files, name, args, tree="radio"):
    path=args["path"]
    if path not in files or not path.endswith((".ts",".tsx")):
        raise ValueError("TypeScriptファイルを指定してください")
    if not (SDK/"typescript.js").exists():
        raise ValueError("Run python lib/typescript/pack.py build/ts/ts.tgz build/sora/tools/typescript")
    params={"textDocument":{"uri":f"file:///wt/{tree}/"+path}}
    if name=="lsp_diagnostics" and sum(p.endswith((".ts",".tsx")) for p in files)>1:
        return request(files,"zcode/projectDiagnostics",{},tree)[:64]
    text=files[path].replace("\r\n","\n")
    if name!="lsp_diagnostics":
        token=args.get("symbol",args.get("after"))
        pattern=re.escape(token)
        if "symbol" in args:
            pattern=r"(?<![\w$])"+pattern+r"(?![\w$])"
        match=re.search(pattern,text)
        if not token or not match:
            raise ValueError("指定した文字列がありません。read_fileで確認してください")
        head=text[:match.end() if "after" in args else match.start()]
        params["position"]=dict(line=head.count("\n"),character=len(head.rsplit("\n",1)[-1].encode("utf-16-le"))//2)
    result=request(files,"textDocument/"+METHODS[name],params,tree)
    if name=="lsp_hover":
        return result["contents"]["value"] if result else None
    if name=="lsp_diagnostics":
        return [item["message"] for item in result["items"]]
    if name=="lsp_completion":
        return [item["label"] for item in result]
    return result


def request(files,method,params,tree="radio"):
    uri=f"file:///wt/{tree}/"
    packet=frame("initialize",{"processId":None,"rootUri":uri,"capabilities":{}},0)+frame("initialized",{})
    for file,body in files.items():
        if file.endswith((".ts",".tsx")):
            doc=dict(uri=uri+file,version=1,languageId="typescriptreact" if file.endswith(".tsx") else "typescript",text=body)
            packet+=frame("textDocument/didOpen",dict(textDocument=doc))
    packet+=frame(method,params,1)+frame("shutdown",None,2)+frame("exit",None)
    try:
        out=subprocess.check_output(["node",HERE/"zcode_lsp.cjs",SDK,tree],input=packet,timeout=12)
    except FileNotFoundError as e:
        raise ValueError("LSPにはホストのNode.jsが必要です") from e
    except subprocess.SubprocessError as e:
        raise ValueError("ZCode language service failed") from e
    while out:
        header,_,out=out.partition(b"\r\n\r\n")
        length=int(header.split(b":")[1])
        reply=json.loads(out[:length])
        out=out[length:]
        if reply["id"]!=1:
            continue
        if "error" in reply:
            raise ValueError(reply["error"]["message"])
        return reply["result"]
    raise ValueError("Missing LSP response")
