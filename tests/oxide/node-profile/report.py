"""Read the serial log, check graph consistency, and export per-operation counts."""
import csv
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path

def summarize(log):
    lines=log.read_text().splitlines()
    assert "profile-ok" in lines
    usage=defaultdict(set)
    nodes,edges=[],[]
    for index,line in enumerate(lines):
        if not line.startswith("BEGIN "):
            continue
        _,test,reps,size=line.split()
        reps=int(reps)
        end=index+1+int(size)
        assert lines[end]=="END "+test
        names={0:"<runtime>"}
        entry,ops,resume,totals={},{},{},Counter()
        inbound,outbound=defaultdict(set),defaultdict(set)
        for row in lines[index+1:end]:
            if row.startswith("N "):
                _,i,n,r,o,name=row.split(" ",5)
                i=int(i)
                names[i]=name.removeprefix("/sd/tools/node/")
                entry[i],ops[i],resume[i]=int(n),int(o),int(r)
            else:
                e,a,b,n=row.split()
                assert e=="E"
                a,b,n=int(a),int(b),int(n)
                inbound[b].add(a)
                outbound[a].add(b)
                totals[b]+=n
                edges.append((test,n/reps,names[a],names[b]))
        assert dict(totals)==entry
        ids=[i for i in entry if not names[i].startswith("/sd/calls.mjs")]
        total=sum(ops[i] for i in ids)
        assert total>0
        print(test,len(ids),round(total/reps,1),"ops")
        for i in sorted(ids,key=ops.get,reverse=True):
            label=names[i]
            usage[label].add(test)
            nodes.append((test,label,(entry[i]-resume[i])/reps,resume[i]/reps,
                          ops[i]/reps,round(100*ops[i]/total,2),len(inbound[i]-{0}),len(outbound[i])))
    assert nodes
    with log.with_name("nodes.csv").open("w",newline="") as f:
        c=csv.writer(f)
        c.writerow(["case","function","calls","resumes","self_ops","pct","callers","callees","cases"])
        c.writerows((*row,len(usage[row[1]])) for row in nodes)
    with log.with_name("edges.csv").open("w",newline="") as f:
        c=csv.writer(f)
        c.writerow(["case","entries","caller","callee"])
        c.writerows(edges)
    template=Path(__file__).with_name("graph.html").read_text(encoding="utf-8")
    data=json.dumps([[(*row,len(usage[row[1]])) for row in nodes],edges]).replace("<",r"\u003c")
    log.with_name("graph.html").write_text(template.replace("DATA_HERE",data),encoding="utf-8")

if __name__=="__main__":
    summarize(Path(sys.argv[1]))
