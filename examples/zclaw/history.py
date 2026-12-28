"""Public conversation and tool events for Sora's offline history reader."""
from contextlib import closing
import difflib
import hashlib
import json
import re
import sqlite3
import time

SCHEMA = """
CREATE TABLE IF NOT EXISTS tasks(id INTEGER PRIMARY KEY,title TEXT,status INTEGER,
 started INTEGER,model TEXT DEFAULT '',tokens INTEGER DEFAULT 0);
CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY,task INTEGER,kind INTEGER,
 label TEXT,body TEXT,path TEXT DEFAULT '',hash TEXT DEFAULT '',patch TEXT DEFAULT '',stamp INTEGER);
CREATE INDEX IF NOT EXISTS timeline ON events(task,id);
"""
SECRET = re.compile(r'(?i)(?:authorization|\bbearer\b|api[_-]?key|password|access[_-]?token|secret|パスワード|sk-[a-z0-9_-]{12,}|-----BEGIN [\w ]*PRIVATE KEY-----)')


def clean(text):
    # Omit the whole field: a credential may span several lines.
    if SECRET.search(text):
        return "機密情報を含むため非表示"
    return text if len(text)<=65536 else text[:65536]+"\n[省略]"


class History:
    def __init__(self,folder,prompt):
        self.path=folder/"history.db"
        self.failed=False
        with closing(sqlite3.connect(self.path)) as db, db:
            db.executescript(SCHEMA)
            self.task=db.execute("INSERT INTO tasks(title,status,started) VALUES(?,0,?)",
                                 (clean(prompt).split("\n")[0][:80],int(time.time()))).lastrowid
        self.add(0,"依頼",prompt)

    def add(self,kind,label,body,path="",digest="",patch=""):
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("INSERT INTO events(task,kind,label,body,path,hash,patch,stamp) VALUES(?,?,?,?,?,?,?,?)",
                       (self.task,kind,clean(label),clean(body),path,digest,clean(patch),int(time.time())))

    def model(self,result):
        with closing(sqlite3.connect(self.path)) as db, db:
            usage=result.get("usage") or {}
            db.execute("UPDATE tasks SET model=?, tokens=tokens+? WHERE id=?",
                       (clean(result.get("model","")),usage.get("total_tokens") or 0,self.task))

    def tool(self,name,args,outcome,tree,before):
        args=args if isinstance(args,dict) else {}
        failed=outcome.startswith("Error:")
        kind=4 if failed else 2
        if name in ("run_tests","lsp_diagnostics"):
            try:
                result=json.loads(outcome)
                failed=not result.get("passed") if name=="run_tests" else bool(result)
            except (ValueError,AttributeError):
                # The harness may truncate long tool results.
                failed=True
            kind=4 if failed else 5
            if name=="run_tests":
                self.failed=failed
        label=name
        path=digest=patch=""
        p=args.get("path")
        files=getattr(tree,"files",None) or {}
        if isinstance(p,str) and p in files:
            path="/wt/"+tree.tree+"/"+p
            label+=" "+p
            digest=hashlib.sha256(files[p].encode()).hexdigest()
            if name=="edit_file" and not failed and before is not None:
                kind=3
                patch="".join(difflib.unified_diff(before.splitlines(True),files[p].splitlines(True),
                                                  "a/"+p,"b/"+p))
        if name=="git":
            label="git "+str(args.get("args",""))
        if name=="run_tests":
            label="QEMU 実行テスト"
        self.add(kind,label,"結果\n"+outcome+"\n引数\n"+json.dumps(args,ensure_ascii=False,indent=1),path,digest,patch)

    def finish(self,text,failed=False):
        self.add(4 if failed else 1,"中断" if failed else "ソラ",text)
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("UPDATE tasks SET status=? WHERE id=?",(2 if failed or self.failed else 1,self.task))
